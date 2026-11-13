#include "../../../src/source/forward_layout.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <nlohmann/json.hpp>
using namespace abcd;
using namespace abcd::source;
namespace {
using Targets=std::array<std::optional<std::uint32_t>,2>;
void Check(bool condition,std::source_location at=std::source_location::current()) {
  if(!condition){std::cerr<<at.line()<<'\n';std::abort();}
}
analysis::ValueProgram Graph(const std::vector<Targets>& targets) {
  analysis::ValueProgram result;
  for(std::uint32_t n=0;n<targets.size();++n) {
    analysis::WorkBlock block{{static_cast<std::uint32_t>(result.ops.size())},1,
        {static_cast<std::uint32_t>(result.edges.size())},0};
    for(std::uint8_t e=0;e<2;++e)if(targets[n][e])
      result.edges.push_back({{n},{*targets[n][e]},e?analysis::FlowEdgeKind::kFallthrough:analysis::FlowEdgeKind::kTaken,block.edge_count++});
    analysis::ValueOp op{};op.block={n};
    op.operation=block.edge_count?analysis::ValueOperation{analysis::ValueNop{}}:analysis::ValueOperation{analysis::ValueReturn{}};
    result.ops.push_back(op);result.blocks.push_back(block);
  }
  return result;
}
template<class F> void Refuses(F action,ControlError expected) {
  try{action();Check(false);}catch(ControlError actual){Check(actual==expected);}
}
std::uint64_t Verify(const std::vector<Targets>& targets) {
  const auto graph=Graph(targets);const ControlGraphView view(graph);
  const analysis::SemanticBudget budget{};ControlQuota quota(budget);
  const auto layout=BuildForwardLayout(view,{0},quota);
  auto exact=budget;exact.bytes-=quota.Remaining().bytes;exact.work-=quota.RemainingWork();
  ControlQuota precisely(exact);Check(BuildForwardLayout(view,{0},precisely)==layout);
  auto short_bytes=exact;--short_bytes.bytes;ControlQuota bytes(short_bytes);
  Refuses([&]{(void)BuildForwardLayout(view,{0},bytes);},ControlError::kResourceLimit);
  auto short_work=exact;--short_work.work;ControlQuota work(short_work);
  Refuses([&]{(void)BuildForwardLayout(view,{0},work);},ControlError::kWorkLimit);
  ControlQuota checked(budget);VerifyForwardLayout(view,{0},layout,checked);
  auto verified=budget;verified.bytes-=checked.Remaining().bytes;verified.work-=checked.RemainingWork();
  ControlQuota verify_exact(verified);VerifyForwardLayout(view,{0},layout,verify_exact);
  auto verify_bytes=verified;--verify_bytes.bytes;ControlQuota insufficient_bytes(verify_bytes);
  Refuses([&]{VerifyForwardLayout(view,{0},layout,insufficient_bytes);},ControlError::kResourceLimit);
  auto verify_work=verified;--verify_work.work;ControlQuota insufficient_work(verify_work);
  Refuses([&]{VerifyForwardLayout(view,{0},layout,insufficient_work);},ControlError::kWorkLimit);
  const auto reject=[&](const ForwardLayout& bad){ControlQuota q(budget);Refuses([&]{VerifyForwardLayout(view,{0},bad,q);},ControlError::kInvalidGraph);};
  if(layout.order.size()>1){auto bad=layout;bad.order[1]=bad.order[0];reject(bad);}
  if(!layout.scopes.empty()) {
    auto bad=layout;bad.scopes[0].first=static_cast<std::uint32_t>(targets.size());reject(bad);
    bad=layout;bad.targets[bad.scopes[0].target.value].reset();reject(bad);
    bad=layout;bad.next_opening[0]=ForwardScopeId{0};reject(bad);
  }
  nlohmann::json output{{"order",nlohmann::json::array()},{"scopes",nlohmann::json::array()},
      {"targets",nlohmann::json::array()},{"openings",nlohmann::json::array()},
      {"edges",nlohmann::json::array()},{"work",exact.work},{"bytes",exact.bytes}};
  for(const auto id:layout.order)output["order"].push_back(id.value);
  for(const auto& scope:layout.scopes)output["scopes"].push_back({scope.first,scope.target.value});
  for(const auto target:layout.targets)output["targets"].push_back(target?nlohmann::json(target->value):nlohmann::json{});
  for(const auto head:layout.openings){auto list=nlohmann::json::array();for(auto id=head;id;id=layout.next_opening[id->value])list.push_back(id->value);output["openings"].push_back(list);}
  for(const auto& block:graph.blocks){auto list=nlohmann::json::array();for(std::uint32_t i=0;i<block.edge_count;++i){const auto e=block.first_edge.value+i;list.push_back({e,graph.edges[e].target.value});}output["edges"].push_back(list);}
  std::cout<<output<<'\n';
  return exact.work;
}
}
int main() {
  Verify({{7,1},{9,2},{4,3},{5,{}},{10,{}},{6,{}},{8,{}},{8,{}},{},{6,{}},{8,{}}});
  std::uint64_t previous=0;
  for(const auto count:{1u,200u,201u,400u,800u}) {
    std::vector<Targets> targets(3*count+1);
    for(std::uint32_t i=0;i<count;++i){const auto n=3*i;targets[n]={n+1,n+2};targets[n+1]={n+2,{}};targets[n+2]={n+3,{}};}
    const auto work=Verify(targets);if(count==400||count==800)Check(work<3*previous);previous=work;
    std::vector<Targets> renamed(targets.size());
    const auto rename=[&](std::uint32_t n){return n?static_cast<std::uint32_t>(targets.size())-n:0u;};
    for(std::uint32_t n=0;n<targets.size();++n)for(std::uint32_t e=0;e<2;++e)
      if(targets[n][e])renamed[rename(n)][e]=rename(*targets[n][e]);
    Verify(renamed);std::cout<<count<<' '<<work<<'\n';
  }
  for(std::uint32_t seed=0;seed<100;++seed) {
    constexpr std::uint32_t size=31;std::vector<Targets> targets(size);
    auto state=seed+1;
    for(std::uint32_t n=0;n+1<size;++n){state=state*1664525u+1013904223u;targets[n]={n+1,n+1+state%(size-n-1)};}
    Verify(targets);
  }
  const auto cyclic=Graph({{1,{}},{0,{}}});ControlQuota cycle({});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(cyclic),{0},cycle);},ControlError::kCycle);
  const auto disconnected=Graph({{}, {}});ControlQuota entries({});
  Refuses([&]{(void)BuildForwardLayout(ControlGraphView(disconnected),{0},entries);},ControlError::kCrossEntry);
  const auto connected=Graph({{1,{}},{}});ControlQuota input({});
  const auto layout=BuildForwardLayout(ControlGraphView(connected),{0},input);ControlQuota verify({});
  Refuses([&]{VerifyForwardLayout(ControlGraphView(disconnected),{0},layout,verify);},ControlError::kInvalidGraph);
}
