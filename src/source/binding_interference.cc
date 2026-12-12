// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "binding_interference.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <stdexcept>
namespace abcd::source {
namespace {
using Error=TreeStructureError;
template<class Accept> void CopyPreferences(const RecoveryFlow& flow,Accept accept) {
  for(const auto& definition:flow.definitions) {
    const auto copied=definition.copy;
    if(copied&&*copied!=definition.binding&&
        flow.bindings[copied->value].kind==BindingKind::kCompilerTemporary&&
        flow.bindings[definition.binding.value].kind==BindingKind::kCompilerTemporary)
      accept(BindingPreference{*copied,definition.binding});
  }
}
class Interference {
 public:
  Interference(const RecoveryFlow& flow,const FlowLiveness& liveness,std::span<const BindingPreference> preferences)
      :flow_(flow),liveness_(liveness),preferences_(preferences) {}
  BindingInterference Run() {
    CopyPreferences(flow_,[&](BindingPreference pair){proposals_.push_back(Pair(pair.first,pair.second));});
    for(const auto pair:preferences_) {
      RequireTree(pair.first.value<flow_.bindings.size()&&pair.second.value<flow_.bindings.size(),Error::kBinding);
      if(pair.first!=pair.second&&flow_.bindings[pair.first.value].kind==BindingKind::kCompilerTemporary&&
          flow_.bindings[pair.second.value].kind==BindingKind::kCompilerTemporary)
        proposals_.push_back(Pair(pair.first,pair.second));
    }
    const auto less=[&](const BindingAffinity& a,const BindingAffinity& b){return Key(a)<Key(b);};
    std::sort(proposals_.begin(),proposals_.end(),less);
    proposals_.erase(std::unique(proposals_.begin(),proposals_.end(),[&](auto a,auto b){return Key(a)==Key(b);}),proposals_.end());
    MarkInterference();
    std::sort(conflicts_.begin(),conflicts_.end(),[&](auto a,auto b){return a<b;});
    conflicts_.erase(std::unique(conflicts_.begin(),conflicts_.end(),[&](auto a,auto b){return a==b;}),conflicts_.end());
    std::size_t conflict=0;
    for(auto& pair:proposals_) {
      const BindingConflict key{pair.first,pair.second};
      while(conflict<conflicts_.size()&&conflicts_[conflict]<key){++conflict;}
      pair.interference=conflict<conflicts_.size()&&conflicts_[conflict]==key;
    }
    BindingInterference result;result.affinities.resize(proposals_.size());
    std::copy(proposals_.begin(),proposals_.end(),result.affinities.begin());
    result.conflicts.resize(conflicts_.size());
    std::copy(conflicts_.begin(),conflicts_.end(),result.conflicts.begin());
    return result;
  }
 private:
  static std::pair<SymbolId,SymbolId> Key(const BindingAffinity& pair){return {pair.first,pair.second};}
  static BindingAffinity Pair(SymbolId a,SymbolId b){return a<b?BindingAffinity{a,b}:BindingAffinity{b,a};}
  void MarkInterference() {
    for(const auto& fact:liveness_.live_in) {
      for(auto edge=flow_.events[fact.point.value].incoming;edge;edge=flow_.edges[*edge].incoming) {
        const auto predecessor=flow_.edges[*edge].from;const auto& event=flow_.events[predecessor.value];
        const auto* definition=event.definition?&flow_.definitions[event.definition->value]:nullptr;
        if(definition&&definition->binding!=fact.binding&&definition->copy!=fact.binding&&
            flow_.bindings[definition->binding.value].kind==BindingKind::kCompilerTemporary&&
            flow_.bindings[fact.binding.value].kind==BindingKind::kCompilerTemporary) {
          const auto pair=Pair(definition->binding,fact.binding);
          conflicts_.push_back({pair.first,pair.second});
        }
      }
    }
  }
  const RecoveryFlow& flow_;const FlowLiveness& liveness_;std::span<const BindingPreference> preferences_;
  std::pmr::vector<BindingAffinity> proposals_;
  std::pmr::vector<BindingConflict> conflicts_;
};
}
std::variant<BindingPreferences,TreeStructureError> FindBindingPreferences(const RecoveryFlow& flow) {
  try {
    BindingPreferences result;
    std::size_t count=0;CopyPreferences(flow,[&](BindingPreference){++count;});
    result.pairs.resize(count);count=0;
    CopyPreferences(flow,[&](BindingPreference pair){result.pairs[count++]=pair;});
    return result;
  }catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
std::variant<BindingInterference,TreeStructureError> FindBindingInterference(
    const RecoveryFlow& flow,const FlowLiveness& liveness,std::span<const BindingPreference> preferences) {
  try{return Interference(flow,liveness,preferences).Run();}
  catch(Error error){return error;}catch(const std::bad_alloc&){return Error::kResourceLimit;}
  catch(const std::length_error&){return Error::kResourceLimit;}
}
}
