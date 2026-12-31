// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "native_arguments.h"
#include "cell_plan.h"
#include <limits>

namespace abcd::source {
namespace {
// ECMA-262 FunctionDeclarationInstantiation creates the strict unmapped
// arguments object before the body. A private cell access stays at its own
// source position. It cannot observe that allocation or edit argument slots.
bool PrivatePrefixAccess(const analysis::ValueProgram& graph, const CellPlan* cells,
    std::span<const std::uint8_t> visited, analysis::OpId id) {
  using namespace analysis;
  const auto& op = graph.ops[id.value];
  if (!cells || id.value >= cells->operations.size() || !cells->operations[id.value]) return false;
  auto effects = LanguageEffect::kEnvironmentRead;
  if (std::holds_alternative<ValueLexicalLoad>(op.operation)) effects = effects | LanguageEffect::kLexicalRead;
  else if (std::holds_alternative<ValueLexicalStore>(op.operation)) effects = effects | LanguageEffect::kLexicalWrite;
  else return false;
  if (op.exceptional != ExceptionalCompletion::kImpossible || op.before_throw != LanguageEffect::kNone ||
      (static_cast<std::uint16_t>(op.normal) & ~static_cast<std::uint16_t>(effects))) return false;
  const auto cell = *cells->operations[id.value];
  if (cell.value >= cells->cells.size()) return false;
  const auto* local = std::get_if<AllocatedCell>(&cells->cells[cell.value].storage);
  if (!local || local->allocation.value >= graph.ops.size()) return false;
  const auto& allocation = graph.ops[local->allocation.value];
  return allocation.life == ValueLife::kLive && std::holds_alternative<ValueEnvironmentPush>(allocation.operation) &&
      allocation.block.value < visited.size() && visited[allocation.block.value] &&
      (allocation.block != op.block || allocation.order < op.order);
}
// Strict arguments are unmapped. These reads stay at their original
// positions, including getters and throws. No closure or explicit call
// in this prefix can expose this invocation's implicit arguments object.
// The slot proof below still requires the original incoming parameters.
bool IndependentRead(const analysis::ValueOp& op) {
  using namespace analysis;
  if (op.exceptional != ExceptionalCompletion::kMayThrow || op.before_throw != op.normal) return false;
  if (const auto* load = std::get_if<ValueModuleRead>(&op.operation))
    return load->domain == ModuleDomain::kOrdinary && load->loading == ModuleLoading::kOrdinary &&
        !op.use_count && op.normal == LanguageEffect::kModuleRead;
  if (op.use_count != 1) return false;
  if (std::holds_alternative<ValueGuard>(op.operation)) return op.normal == LanguageEffect::kGuard;
  const auto* read = std::get_if<ValueNamedRead>(&op.operation);
  return read && read->lookup == PropertyLookup::kObject &&
      op.normal == (LanguageEffect::kHeapRead | LanguageEffect::kUserCode);
}
}  // namespace
std::variant<NativeArgumentsProof,NativeArgumentsError> ProveNativeArguments(
    const analysis::ValueProgram& graph,CallableKind callable,const CellPlan* cells, SourceContract contract) {
  using namespace analysis;
  using Error=NativeArgumentsError;
  if(IsArrowCallable(callable)||!graph.arguments) return Error::kOwner;
  if (cells && (cells->revision != graph.revision || cells->cfg_revision != graph.cfg_revision))
    return Error::kCorrespondence;
  if(graph.ops.size()>UINT32_MAX || graph.values.size()>UINT32_MAX || graph.blocks.size()>UINT32_MAX)
    throw TreeStructureError::kResourceLimit;
  std::optional<OpId> snapshot;
  for(std::uint32_t i=0;i<graph.ops.size();++i) {
    const auto& op=graph.ops[i];
    if(op.life!=ValueLife::kLive||!std::holds_alternative<ValueArgumentSnapshot>(op.operation))continue;
    if(snapshot)return Error::kMultiplicity;snapshot=OpId{i};
  }
  if(!snapshot||graph.blocks.empty())return Error::kEntry;
  std::vector<std::uint8_t> seen;seen.resize(graph.blocks.size());
  std::vector<std::optional<WorkBlockId>> predecessor;predecessor.resize(graph.blocks.size());
  WorkBlockId block{0};bool found=false;
  while(!found) {
    if(block.value>=graph.blocks.size()||seen[block.value])return Error::kEntry;
    seen[block.value]=1;const auto& body=graph.blocks[block.value];
    if(body.first_op.value>graph.ops.size() || body.op_count>graph.ops.size()-body.first_op.value ||
        body.first_edge.value>graph.edges.size() || body.edge_count>graph.edges.size()-body.first_edge.value)
      return Error::kCorrespondence;
    for(std::uint32_t i=0;i<body.op_count;++i) {
      const auto at=OpId{body.first_op.value+i};if(at.value>=graph.ops.size())return Error::kCorrespondence;
      const auto& op=graph.ops[at.value];if(op.life!=ValueLife::kLive)continue;
      if(at==*snapshot){found=true;break;}
      // Environment allocation and frame transport are private invocation
      // setup, not an observable access. Allocation failure is excluded by V6.
      const bool environment=std::holds_alternative<ValueEnvironmentPush>(op.operation)||
          std::holds_alternative<ValueCurrentEnvironment>(op.operation);
      if(environment || PrivatePrefixAccess(graph, cells, seen, at))continue;
      if (contract == SourceContract::kLanguageSourceV10 && IndependentRead(op)) continue;
      if(op.normal!=LanguageEffect::kNone||op.before_throw!=LanguageEffect::kNone||
          op.exceptional!=ExceptionalCompletion::kImpossible||
          std::holds_alternative<ValueBranch>(op.operation)||
          std::holds_alternative<ValueReturn>(op.operation)||
          std::holds_alternative<ValueThrow>(op.operation))return Error::kEntry;
    }
    if(found)break;
    std::optional<WorkBlockId> next;
    for(std::uint32_t i=0;i<body.edge_count;++i){const auto& edge=graph.edges[body.first_edge.value+i];if(edge.kind==FlowEdgeKind::kException)return Error::kEntry;if(next)return Error::kEntry;next=edge.target;}
    if(!next || next->value>=predecessor.size())return Error::kEntry;predecessor[next->value]=block;block=*next;
  }
  for(const auto& edge:graph.edges) {
    if(edge.target.value>=seen.size())return Error::kCorrespondence;
    if(seen[edge.target.value] && predecessor[edge.target.value]!=edge.source)return Error::kEntry;
  }
  const auto& op=graph.ops[snapshot->value];
  if(op.use_count!=graph.arguments->frame.parameters || std::get<ValueArgumentSnapshot>(op.operation).slots!=op.use_count)
    return Error::kParameter;
  if(op.first_use.value>graph.uses.size() || op.use_count>graph.uses.size()-op.first_use.value)
    return Error::kCorrespondence;
  // DefaultBody deliberately clears original value correspondence: its entry
  // formals are initialized source parameters, not incoming argument slots.
  // Do not mistake a projected ParameterEntry for an immutable supplied value.
  if(op.use_count && graph.input.values.empty())return Error::kParameter;
  constexpr auto unknown=std::numeric_limits<std::uint32_t>::max();
  constexpr auto invalid=unknown-1;
  std::vector<std::uint32_t> roots;roots.resize(graph.values.size());
  std::fill(roots.begin(),roots.end(),unknown);
  std::vector<std::uint32_t> path;path.reserve(graph.values.size());
  for(std::uint32_t i=0;i<op.use_count;++i) {
    const auto* value=std::get_if<ValueId>(&graph.uses[op.first_use.value+i].operand);
    if(!value||value->value>=roots.size())return Error::kParameter;
    auto at=value->value;path.clear();std::uint32_t root=invalid;
    while(roots[at]==unknown) {
      roots[at]=invalid;path.push_back(at);
      const auto& definition=graph.values[at];
      if(const auto* entry=std::get_if<EntryDefinition>(&definition.origin)) {
        if(const auto* parameter=std::get_if<ParameterEntry>(entry))root=parameter->index;
        break;
      }
      const auto* result=std::get_if<OpResult>(&definition.origin);
      if(!result||result->op.value>=graph.ops.size())break;
      const auto& copy=graph.ops[result->op.value];
      if(!std::holds_alternative<ValueCopy>(copy.operation)||copy.use_count!=1||copy.first_use.value>=graph.uses.size())break;
      const auto* input=std::get_if<ValueId>(&graph.uses[copy.first_use.value].operand);
      if(!input||input->value>=roots.size())break;at=input->value;
      if(roots[at]!=unknown)root=roots[at];
    }
    if(path.empty())root=roots[at];
    for(auto id:path){roots[id]=root;}
    if(root!=i)return Error::kParameter;
  }
  return NativeArgumentsProof{*snapshot,graph.revision,*graph.arguments};
}
void VerifyNativeArgumentsNames(const FunctionTree& tree) {
  // Native arguments is owned by THIS function, never a free/global name.
  // Captured snapshots in another non-arrow function retain a named source
  // storage; they are not rewritten to that descendant's invocation carrier.
  for(const auto& symbol:tree.symbols){RequireTree(symbol.name.value<tree.names.size(),TreeStructureError::kName);const auto& name=tree.names[symbol.name.value];RequireTree(name!=u"arguments",TreeStructureError::kBinding);}
}
}  // namespace abcd::source
