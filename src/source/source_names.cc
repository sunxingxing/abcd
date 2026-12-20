// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "source_names.h"
#include "tree_checks.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace abcd::source {
std::variant<SourceNameFacts,TreeStructureError> AnalyzeSourceNames(
    const RecoveryFlow& flow,std::span<const SourceBindingPresence> presence,
    std::span<const SourceBindingShadow> canonical, SourceNameIndex storage) {
  try {
    PhaseArena scratch;
    SourceNameFacts result;
    result.index = std::move(storage);
    result.index.ranges.clear();
    result.index.scope_peer.clear();
    result.index.enclosing.clear();
    const auto count=flow.bindings.size();
    const auto spellings = flow.SourceSpellings();
    const auto regions = flow.SourceRegions();
    RequireTree(presence.size()==count&&spellings.size()==count,TreeStructureError::kOwnership);
    result.index.precision.assign(count, SourceNameResolution::kResolved);
    // Retirement alone needs the optional parent and same-region links.
    // Empty columns mean no such links, including for a nonempty scope.
    for(const auto spelling:spellings){RequireTree(spelling.value<count,TreeStructureError::kOwnership);}
    for(const auto spelling:flow.SourceNameSpellings()){RequireTree(!spelling||spelling->value<count,TreeStructureError::kOwnership);}
    // Prove the inverse against this layout even for manually supplied data.
    // A bijection excludes overlap, peers and shadow chains. Neither the
    // binding's region nor its retention is a property of that bijection.
    if (canonical.empty() && flow.source_scope_layout) {
      const auto& owners = flow.source_scope_layout->spelling_owners;
      bool bijective = owners.size() == count;
      for (std::size_t i = 0; bijective && i < count; ++i) {
        const auto owner = owners[i];
        bijective = owner.value < count && spellings[owner.value].value == i;
      }
      if (bijective) {
        result.index.ranges.reserve(count);
        for (const auto owner : owners) {
          const auto id = owner.value;
          const auto spelling = spellings[id];
          const bool retained = presence[id] == SourceBindingPresence::kRetained;
          RequireTree(retained || presence[id] == SourceBindingPresence::kElided, TreeStructureError::kOwnership);
          if (const auto region = flow.BindingRegion(owner)) {
            RequireTree(region->value < regions.size(), TreeStructureError::kOwnership);
            const auto range = regions[region->value];
            RequireTree(range.first < range.last, TreeStructureError::kOwnership);
            if (retained) result.index.ranges.push_back({spelling, range, owner});
          } else if (retained && std::holds_alternative<EnclosingBindingScope>(flow.bindings[id].scope)) {
            result.index.ranges.push_back({spelling, {{0}, {std::numeric_limits<std::size_t>::max()}}, owner});
          } else if (retained) {
            result.index.precision[spelling.value] = SourceNameResolution::kUnmodeled;
          }
        }
        return result;
      }
    }
    std::pmr::vector<std::optional<SymbolId>> parents{&scratch}, heads{&scratch}, next{&scratch}, nearest{&scratch};
    std::pmr::vector<SymbolId> ready{&scratch};std::pmr::vector<std::size_t> depth{&scratch};
    for(const auto& shadow:canonical) {
      RequireTree(shadow.binding.value<count,TreeStructureError::kOwnership);
      if(shadow.region) {
        RequireTree(shadow.region->value<regions.size(),TreeStructureError::kOwnership);
        const auto region=regions[shadow.region->value];
        RequireTree(region.first<region.last,TreeStructureError::kOwnership);
      }
      if(!shadow.shadowing){result.index.precision[spellings[shadow.binding.value].value]=SourceNameResolution::kUnmodeled;continue;}
      const auto child=*shadow.shadowing;
      if (parents.empty()) {
        parents.resize(count);heads.resize(count);next.resize(count);
      }
      RequireTree(child.value<count&&child!=shadow.binding&&!parents[child.value]&&
          spellings[child.value]==spellings[shadow.binding.value],TreeStructureError::kOwnership);
      parents[child.value]=shadow.binding;next[child.value]=heads[shadow.binding.value];heads[shadow.binding.value]=child;
    }
    // In the absence of a canonical shadow edge every binding is a root.
    // The interval sweep below still checks all current lexical overlap.
    if (!parents.empty()) {
      nearest.resize(count);ready.resize(count);depth.resize(count);
      std::size_t queued=0;
      for(std::size_t i=0;i<count;++i){if(!parents[i])ready[queued++]={static_cast<std::uint32_t>(i)};}
      for(std::size_t at=0;at<queued;++at) {
        const auto node=ready[at];const auto parent=parents[node.value];
        depth[node.value]=parent?depth[parent->value]+1:0;
        if(presence[node.value]==SourceBindingPresence::kRetained)nearest[node.value]=node;
        else if(parent)nearest[node.value]=nearest[parent->value];
        for(auto child=heads[node.value];child;child=next[child->value]) {
          RequireTree(queued<count,TreeStructureError::kOwnership);ready[queued++]=*child;
        }
      }
      RequireTree(queued==count,TreeStructureError::kOwnership);
    }
    struct BindingRange {SymbolId binding;SourceSpellingId spelling;SourceRegion region;bool external=false;};
    std::pmr::vector<BindingRange> bindings{&scratch};std::pmr::vector<std::size_t> stack{&scratch};
    std::pmr::vector<std::optional<std::size_t>> active{&scratch};active.resize(count);
    bindings.reserve(count);stack.resize(count);
    for(std::size_t i=0;i<count;++i) {
      RequireTree(presence[i]==SourceBindingPresence::kRetained||presence[i]==SourceBindingPresence::kElided,
          TreeStructureError::kOwnership);
      const SymbolId binding{static_cast<std::uint32_t>(i)};const auto spelling=spellings[i];
      if(const auto region=flow.BindingRegion(binding)) {
        RequireTree(region->value<regions.size(),TreeStructureError::kOwnership);
        const auto range=regions[region->value];RequireTree(range.first<range.last,TreeStructureError::kOwnership);
        bindings.push_back({binding,spelling,range,false});
      } else if(std::holds_alternative<EnclosingBindingScope>(flow.bindings[i].scope)) {
        // The adapter explicitly proves an enclosing environment.
        // Canonical parent identity orders self/capture/module/parameter layers;
        // they cover every body position without guessing an AST container.
        bindings.push_back({binding,spelling,{{0},{std::numeric_limits<std::size_t>::max()}},true});
      } else if(presence[i]==SourceBindingPresence::kRetained)result.index.precision[spelling.value]=SourceNameResolution::kUnmodeled;
    }
    std::sort(bindings.begin(),bindings.end(),[&](const auto& a,const auto& b){
      if(a.spelling!=b.spelling)return a.spelling<b.spelling;
      if(a.region.first!=b.region.first)return a.region.first<b.region.first;
      if(a.region.last!=b.region.last)return a.region.last>b.region.last;
      if(a.external!=b.external)return a.external;
      if(!depth.empty()&&depth[a.binding.value]!=depth[b.binding.value])return depth[a.binding.value]<depth[b.binding.value];
      return a.binding<b.binding;
    });
    RequireTree(count<=std::numeric_limits<std::size_t>::max()/2,TreeStructureError::kResourceLimit);
    result.index.ranges.reserve(bindings.size()*2);
    RequireTree(canonical.size()<=std::numeric_limits<std::size_t>::max()-count,TreeStructureError::kResourceLimit);
    std::size_t pending = 0;
    SourcePosition cursor{};std::optional<SourceSpellingId> spelling;
    const auto emit=[&](SourcePosition end) {
      if(pending&&cursor<end) {
        auto& ranges = result.index.ranges;
        if(const auto at=active[stack[pending-1]]) {
          const auto& binding=bindings[*at];
          if(!ranges.empty()&&ranges.back().spelling==binding.spelling&&ranges.back().binding==binding.binding&&ranges.back().region.last==cursor)ranges.back().region.last=end;
          else ranges.push_back({binding.spelling,{cursor,end},binding.binding});
        }
      }
      cursor=end;
    };
    const auto finish=[&]() {while(pending){emit(bindings[stack[pending-1]].region.last);--pending;}};
    for(std::size_t i=0;i<bindings.size();++i) {
      const auto& binding=bindings[i];
      if(spelling!=binding.spelling){finish();spelling=binding.spelling;cursor=binding.region.first;}
      while(pending&&bindings[stack[pending-1]].region.last<=binding.region.first) {
        emit(bindings[stack[pending-1]].region.last);--pending;
      }
      emit(binding.region.first);
      std::optional<std::size_t> parent_active;
      if(pending) {
        const auto& parent=bindings[stack[pending-1]];
        // Lexical intervals are nested or disjoint by scope semantics. Crossing
        // intervals are invalid adapter provenance, never a compiler pattern.
        RequireTree(binding.region.last<=parent.region.last,TreeStructureError::kOwnership);
        parent_active=active[stack[pending-1]];
      }
      if(i&&!binding.external) {
        const auto& previous=bindings[i-1];
        if(!previous.external&&previous.spelling==binding.spelling&&previous.region.first==binding.region.first&&previous.region.last==binding.region.last) {
          if (result.index.scope_peer.empty()) result.index.scope_peer.resize(count);
          const auto peer=result.index.scope_peer[previous.binding.value].value_or(previous.binding);
          result.index.scope_peer[previous.binding.value]=peer;result.index.scope_peer[binding.binding.value]=peer;
        }
      }
      if (parent_active) {
        if (result.index.enclosing.empty()) result.index.enclosing.resize(count);
        result.index.enclosing[binding.binding.value] = bindings[*parent_active].binding;
      }
      if(presence[binding.binding.value]==SourceBindingPresence::kRetained) {
        if(parent_active) {
          const auto& parent=bindings[*parent_active];
          if(binding.region.first==parent.region.first&&binding.region.last==parent.region.last) {
            const auto original_parent=parents.empty()?std::nullopt:parents[binding.binding.value];
            const auto retained_parent=original_parent?nearest[original_parent->value]:std::nullopt;
            if((!binding.external&&!parent.external)||(binding.external&&parent.external&&retained_parent!=parent.binding))
              result.index.precision[binding.spelling.value]=SourceNameResolution::kAmbiguous;
          }
          result.shadows.push_back({parent.binding,flow.BindingRegion(binding.binding),binding.binding});
        }
        active[i]=i;
      }else active[i]=parent_active;
      stack[pending++]=i;
    }
    finish();
    for(const auto& shadow:canonical){if(!shadow.shadowing)result.shadows.push_back(shadow);}
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<SourceNameResults,TreeStructureError> ResolveSourceNames(
    const RecoveryFlow& flow,const SourceNameIndex& index,std::span<const SourceNameQuery> queries) {
  try {
    SourceNameResults result;result.resolutions.resize(queries.size());
    const auto spellings = flow.SourceSpellings();
    const auto names = flow.SourceNameSpellings();
    const auto occurrences = flow.SourceOccurrences();
    for(std::size_t i=0;i<queries.size();++i) {
      const auto& query=queries[i];auto& resolution=result.resolutions[i];resolution=SourceNameResolution::kUnmodeled;
      std::optional<SourceSpellingId> spelling;
      const auto* symbol=std::get_if<SymbolId>(&query.name);
      if(symbol){RequireTree(symbol->value<spellings.size(),TreeStructureError::kOwnership);spelling=spellings[symbol->value];}
      else {const auto name=std::get<NameId>(query.name);RequireTree(name.value<names.size(),TreeStructureError::kOwnership);spelling=names[name.value];}
      if(!spelling){resolution=SourceNameResolution::kResolved;continue;}
      RequireTree(spelling->value<index.precision.size(),TreeStructureError::kOwnership);
      if(index.precision[spelling->value]!=SourceNameResolution::kResolved){resolution=index.precision[spelling->value];continue;}
      if(!query.owner)continue;
      RequireTree(query.owner->value<occurrences.size(),TreeStructureError::kOwnership);
      const auto position=occurrences[query.owner->value];if(!position)continue;
      const auto found=std::upper_bound(index.ranges.begin(),index.ranges.end(),std::pair{*spelling,*position},[&](const auto& key,const auto& range){
        return key < std::pair{range.spelling,range.region.first};});
      const SourceNameRange* active=nullptr;
      if(found!=index.ranges.begin()) {
        const auto& range=*(found-1);if(range.spelling==*spelling&&range.region.first<=*position&&*position<range.region.last)active=&range;
      }
      resolution=active?(symbol&&*symbol==active->binding?SourceNameResolution::kResolved:SourceNameResolution::kShadowed):
          symbol?SourceNameResolution::kUnavailable:SourceNameResolution::kResolved;
    }
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<SourceNameResults,TreeStructureError> ResolveSourceNames(
    const RecoveryFlow& flow,std::span<const SourceNameQuery> queries) {
  if(flow.source_names)return ResolveSourceNames(flow,*flow.source_names,queries);
  try {
    SourceNameResults result;result.resolutions.resize(queries.size());
    for(auto& resolution:result.resolutions){resolution=SourceNameResolution::kUnmodeled;}
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}
