// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "storage_coalescing.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>
namespace abcd::source {
namespace {
struct ConflictOrder {
  bool operator()(SymbolId a,SymbolId b) const {return a<b;}
};
class Coalescing {
 public:
  Coalescing(const BindingInterference& facts,std::span<const StorageBinding> bindings,StorageNames names):facts_(facts),bindings_(bindings),names_(names) {}
  StorageCoalescing Run() {
    parents_.resize(bindings_.size());sizes_.resize(bindings_.size());
    retained_.resize(bindings_.size());neighbors_.reserve(bindings_.size());
    regions_.resize(bindings_.size());unlocated_.resize(bindings_.size());
    reachable_.resize(bindings_.size());
    for(std::size_t i=0;i<bindings_.size();++i){
      parents_[i]=SymbolId{static_cast<std::uint32_t>(i)};sizes_[i]=1;
      regions_[i]=bindings_[i].reference_region;unlocated_[i]=bindings_[i].unlocated_reference;
      reachable_[i]=bindings_[i].reachable_references;
      neighbors_.emplace_back(ConflictOrder{});}
    for(const auto& conflict:facts_.conflicts){CheckPair(conflict.first,conflict.second);
      neighbors_[conflict.first.value].insert(conflict.second);
      neighbors_[conflict.second.value].insert(conflict.first);}
    for(const auto& pair:facts_.affinities){CheckPair(pair.first,pair.second);
      if(!bindings_[pair.first.value].eligible||!bindings_[pair.second.value].eligible)continue;
      auto a=Find(pair.first),b=Find(pair.second);
      if(a==b||neighbors_[a.value].contains(b))continue;
      // Group construction owns interference only. Each removed group's weight
      // at least doubles, bounding repeated adjacency rewrites. Candidate
      // ranking waits for complete reference extents, never discards a member.
      if(sizes_[a.value]<sizes_[b.value])std::swap(a,b);
      const auto region=Join(regions_[a.value],regions_[b.value]);
      const bool unlocated=unlocated_[a.value]||unlocated_[b.value];
      // All adjacency sets use the same phase allocator. Retarget each
      // reverse arc in place, then transfer the forward nodes together.
      // Common neighbors retain their existing arc in both directions.
      auto& retired = neighbors_[b.value];
      for (auto neighbor : retired) {
        auto& reverse = neighbors_[neighbor.value];
        auto arc = reverse.extract(b);
        RequireTree(!arc.empty(), TreeStructureError::kOwnership);
        arc.value() = a;
        reverse.insert(std::move(arc));
      }
      neighbors_[a.value].merge(retired);
      retired.clear();
      parents_[b.value]=a;sizes_[a.value]+=sizes_[b.value];
      regions_[a.value]=region;unlocated_[a.value]=unlocated;
      reachable_[a.value]=Join(reachable_[a.value],reachable_[b.value]);
    }
    IndexNames();
    // Rank every member against its FINAL group. Covers can change when a
    // later union extends observations; ranking only previous winners would
    // lose a now-useful slot and make recovery depend on affinity order.
    for(std::size_t i=0;i<bindings_.size();++i) {
      const SymbolId id{static_cast<std::uint32_t>(i)};
      const auto group=Find(id);auto& retained=retained_[group.value];
      retained=retained?Prefer(*retained,id,regions_[group.value],unlocated_[group.value],reachable_[group.value]):id;
    }
    StorageCoalescing result;result.storage.resize(bindings_.size());
    for(std::size_t i=0;i<bindings_.size();++i){const SymbolId id{static_cast<std::uint32_t>(i)};
      const auto root=*retained_[Find(id).value];if(root!=id)result.storage[i]=root;}
    return result;
  }
 private:
  void CheckPair(SymbolId a,SymbolId b) const {
    RequireTree(a.value<bindings_.size()&&b.value<bindings_.size()&&a!=b,TreeStructureError::kBinding);
  }
  SymbolId Find(SymbolId id) {
    auto root=id;
    while(parents_[root.value]!=root){root=parents_[root.value];}
    while(id!=root){const auto next=parents_[id.value];parents_[id.value]=root;id=next;}
    return root;
  }
  template<class Region>
  static std::optional<Region> Join(std::optional<Region> a,std::optional<Region> b) {
    if(!a)return b;if(!b)return a;
    return Region{std::min(a->first,b->first),std::max(a->last,b->last)};
  }
  static bool Covers(const StorageBinding& binding,std::optional<SourceRegion> region,bool unlocated) {
    if(!binding.binding_region)return true;
    if(unlocated)return false;
    return !region||(binding.binding_region->first<=region->first&&binding.binding_region->last>=region->last);
  }
  static bool Initialized(const StorageBinding& binding,std::optional<CompletionRegion> references) {
    return !references||(binding.initialized_region&&binding.initialized_region->first<=references->first&&
        binding.initialized_region->last>=references->last);
  }
  void IndexNames() {
    // Sort current observations by final interference group. Each nearest
    // spelling shadow asks one interval query, never every group member/use.
    struct Observation {SymbolId group;SourcePosition position;};
    struct Range {std::size_t first=0,last=0;};
    name_blocked_.resize(bindings_.size());
    if(names_.shadows.empty())return;
    std::pmr::vector<Observation> observations{&scratch};std::pmr::vector<Range> ranges{&scratch};
    observations.resize(names_.references.size());ranges.resize(bindings_.size());
    for(std::size_t i=0;i<observations.size();++i) {
      const auto reference=names_.references[i];
      RequireTree(reference.binding.value<bindings_.size(),TreeStructureError::kBinding);
      observations[i]={Find(reference.binding),reference.position};
    }
    std::sort(observations.begin(),observations.end(),[&](const auto& a,const auto& b){
      return a.group!=b.group?a.group<b.group:a.position<b.position;});
    for(std::size_t i=0;i<observations.size();++i) {
      auto& range=ranges[observations[i].group.value];
      if(!i||observations[i-1].group!=observations[i].group)range.first=i;
      range.last=i+1;
    }
    for(const auto& shadow:names_.shadows) {
      RequireTree(shadow.binding.value<bindings_.size(),TreeStructureError::kBinding);
      if(!shadow.region){name_blocked_[shadow.binding.value]=1;continue;}
      RequireTree(shadow.region->first<shadow.region->last,TreeStructureError::kOwnership);
      const auto range=ranges[Find(shadow.binding).value];
      const auto begin=observations.begin()+range.first,end=observations.begin()+range.last;
      const auto found=std::lower_bound(begin,end,shadow.region->first,[&](const auto& observation,SourcePosition wanted){
        return observation.position<wanted;});
      if(found!=end&&found->position<shadow.region->last)name_blocked_[shadow.binding.value]=1;
    }
  }
  SymbolId Prefer(SymbolId a,SymbolId b,std::optional<SourceRegion> region,bool unlocated,
      std::optional<CompletionRegion> references) {
    const auto& left=bindings_[a.value];const auto& right=bindings_[b.value];
    // Reject no group here: rank each member against the final shared reference
    // extent. A wider scope alone must not bias source style.
    const bool left_covers=Covers(left,region,unlocated)&&Initialized(left,references);
    const bool right_covers=Covers(right,region,unlocated)&&Initialized(right,references);
    if(left_covers!=right_covers)return left_covers?a:b;
    // Current shadows are only a preference: another group may retire them.
    // Do not let that stale preference outrank proven completion/lifetime.
    if(name_blocked_[a.value]!=name_blocked_[b.value])return name_blocked_[a.value]?b:a;
    if(left.unique_spelling!=right.unique_spelling)return left.unique_spelling?a:b;
    if(left.native_declaration!=right.native_declaration)return left.native_declaration?a:b;
    if(left.initialization_order!=right.initialization_order){
      if(!left.initialization_order)return b;if(!right.initialization_order)return a;
      return *left.initialization_order<*right.initialization_order?a:b;}
    return a<b?a:b;
  }
  const BindingInterference& facts_;std::span<const StorageBinding> bindings_;StorageNames names_;
  PhaseArena scratch;
  std::pmr::vector<std::uint8_t> name_blocked_{&scratch};
  std::pmr::vector<SymbolId> parents_{&scratch};std::pmr::vector<std::optional<SymbolId>> retained_{&scratch};std::pmr::vector<std::size_t> sizes_{&scratch};
  std::pmr::vector<std::optional<SourceRegion>> regions_{&scratch};std::pmr::vector<std::uint8_t> unlocated_{&scratch};
  std::pmr::vector<std::optional<CompletionRegion>> reachable_{&scratch};
  std::pmr::vector<std::pmr::set<SymbolId,ConflictOrder>> neighbors_{&scratch};
};
}
std::variant<StorageCoalescing,TreeStructureError> PlanStorageCoalescing(
    const BindingInterference& facts,std::span<const StorageBinding> bindings,StorageNames names) {
  try{return Coalescing(facts,bindings,names).Run();}
  catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}
