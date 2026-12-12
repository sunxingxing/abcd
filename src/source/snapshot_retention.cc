// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "snapshot_projection.h"
#include "tree_checks.h"
#include <limits>
#include <stdexcept>
namespace abcd::source {
std::variant<SnapshotRetention,TreeStructureError> PlanSnapshotRetention(
    const RecoveryFlow& current,const RecoveryFlow& draft,std::span<const SnapshotMove> moves,
    std::span<const SourceRetentionDemand> prerequisites) {
  try {
    SnapshotRetention result;
    std::vector<SourceRetirement> candidates;
    std::vector<SourceRetirementQuery> queries;
    std::vector<SourceRetentionDemand> demands;
    candidates.resize(current.bindings.size());result.selections.resize(moves.size());
    RequireTree(draft.references.size()<=std::numeric_limits<std::size_t>::max()-draft.names.size(),TreeStructureError::kResourceLimit);
    queries.resize(draft.references.size()+draft.names.size());
    // Scope, storage dependency and transport retention per lookup; two nested edges or
    // one missing-owner demand per move, plus supplied effect/unit obligations.
    constexpr std::size_t kLookupDemands=3,kMoveDemands=2;
    const auto remaining=std::numeric_limits<std::size_t>::max()-prerequisites.size();
    RequireTree(queries.size()<=remaining/kLookupDemands&&
        moves.size()<=(remaining-queries.size()*kLookupDemands)/kMoveDemands,TreeStructureError::kResourceLimit);
    demands.resize(prerequisites.size()+queries.size()*kLookupDemands+moves.size()*kMoveDemands);
    for(const auto& move:moves) {
      RequireTree(move.binding.value<candidates.size()&&move.value.value<draft.expression_transports.size()&&
          candidates[move.binding.value]==SourceRetirement::kFixed,TreeStructureError::kOwnership);
      candidates[move.binding.value]=SourceRetirement::kProposed;
    }
    std::copy(prerequisites.begin(),prerequisites.end(),demands.begin());
    std::size_t query_count=0,demand_count=prerequisites.size();
    const auto retain=[&](SymbolId binding){demands[demand_count++]={binding,{}};};
    const auto lookup=[&](SourceNameQuery name,SymbolId root) {
      RequireTree(root.value<candidates.size()&&candidates[root.value]==SourceRetirement::kProposed,TreeStructureError::kOwnership);
      if(!name.owner){retain(root);return;}
      if(const auto* binding=std::get_if<SymbolId>(&name.name)) {
        RequireTree(binding->value<candidates.size(),TreeStructureError::kOwnership);
        if(!current.BindingInScope(*binding,name.owner))retain(root);
        if(candidates[binding->value]==SourceRetirement::kProposed) {
          // Restoring a transport makes its original reads required again.
          // Close that def-use dependency before another candidate's storage
          // can disappear; the unchanged occurrence needs no motion query.
          demands[demand_count++]={*binding,root};retain(root);return;
        }
      }
      queries[query_count++]={name,root,{}};
    };
    for(const auto& reference:draft.references) {
      const auto* expression=std::get_if<ExprId>(&reference.site);if(!expression)continue;
      RequireTree(expression->value<draft.expression_transports.size(),TreeStructureError::kOwnership);
      if(const auto root=draft.expression_transports[expression->value])lookup({reference.binding,reference.owner},*root);
    }
    for(const auto& name:draft.names) {
      RequireTree(name.site.value<draft.expression_transports.size(),TreeStructureError::kOwnership);
      if(const auto root=draft.expression_transports[name.site.value])lookup({name.name,name.owner},*root);
    }
    for(const auto& move:moves) {
      const auto root=draft.expression_transports[move.value.value];
      if(!root){retain(move.binding);continue;}
      RequireTree(root->value<candidates.size()&&candidates[root->value]==SourceRetirement::kProposed,TreeStructureError::kOwnership);
      if(*root!=move.binding) {
        demands[demand_count++]={move.binding,*root};demands[demand_count++]={*root,move.binding};
      }
    }
    queries.resize(query_count);demands.resize(demand_count);
    auto analyzed=AnalyzeSourceNameRetirement(current,candidates,queries,demands);
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    const auto& retirement=std::get<SourceNameRetirement>(analyzed);
    for(std::size_t i=0;i<moves.size();++i) {
      result.selections[i]=retirement.presence[moves[i].binding.value]==SourceBindingPresence::kRetained?
          SnapshotSelection::kRetain:SnapshotSelection::kForward;
    }
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}
