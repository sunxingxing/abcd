// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "concurrent_tree.h"
#include "concurrent_completion.h"
#include "concurrent_async.h"
#include <algorithm>
#include <set>
#include "phased_parameter_defaults.h"
namespace abcd::source {
bool MatchesConcurrentCaptureSyntax(const FunctionTree& tree, bool require_signature) {
  const auto& capture = tree.concurrent->ParameterCapture();
  if (const auto* async = tree.concurrent->Async(); async && async->defaults) {
    // The residual tree is checked once before signature attachment.
    // Publication must use the same certificate and every captured symbol.
    if (capture || (tree.phased_defaults && tree.phased_defaults != async->defaults)) return false;
    std::set<std::pair<std::uint32_t, std::uint32_t>> storage;
    std::set<SymbolId> symbols;
    for (const auto& entry : async->defaults->Evidence().defaults) {
      const auto* read = std::get_if<SignatureCapture>(&entry.fallback);
      if (!read) continue;
      storage.emplace(read->storage.depth.value, read->storage.slot.value);
      if (!tree.phased_defaults && !require_signature) continue;
      if (!tree.phased_defaults || entry.ordinal >= tree.parameters.size()) return false;
      const auto init = tree.parameters[entry.ordinal].initializer;
      if (!init || init->value >= tree.expressions.size()) return false;
      const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[init->value].expression);
      if (!symbol) return false;
      symbols.insert(symbol->symbol);
    }
    if (tree.captures.size() != storage.size()) return false;
    if (!tree.phased_defaults) return true;
    for (const auto& binding : tree.captures)
      if (!symbols.erase(binding.symbol)) return false;
    return symbols.empty();
  }
  if (!capture) return tree.captures.empty();
  if (tree.captures.size() != 1 || capture->parameter >= tree.parameters.size()) return false;
  const auto initializer = tree.parameters[capture->parameter].initializer;
  // The plain tree is checked before BuildDefaultSignature attaches initializers.
  if (!initializer) return !require_signature && tree.signature.empty();
  if (initializer->value >= tree.expressions.size()) return false;
  const auto& expression = tree.expressions[initializer->value];
  const auto* read = std::get_if<SymbolExpr>(&expression.expression);
  if (!read || read->symbol != tree.captures.front().symbol || expression.origin.value != capture->origin.value)
    return false;
  return std::ranges::any_of(tree.signature, [&](const SignaturePlacement& placement) {
    return placement.parameter.value == capture->parameter && placement.operation == capture->operation &&
        placement.origin == expression.origin;
  });
}

namespace {
using Error=TreeStructureError;
void Match(const FunctionTree& tree,analysis::IrRevision revision,analysis::CfgRevision cfg_revision) {
  RequireTree(tree.concurrent && tree.concurrent->Identity()==tree.identity&&tree.concurrent->Method()==tree.method &&
      tree.concurrent->Revision()==revision&&tree.concurrent->CfgRevision()==cfg_revision&&
      ConcurrentOutput(tree.identity.contract)==ConcurrentOutputPolicy::kArkDirectiveV1&&
      IsConcurrentCallable(tree.callable) && tree.concurrent->Callable()==tree.callable &&
      (!IsMethodCallable(tree.callable) || tree.home_object==HomeObjectBinding::kClass) &&
      IsAsyncCallable(tree.callable)==(tree.concurrent->Async()!=nullptr)&&tree.strictness==Strictness::kStrict&&
      MatchesConcurrentCaptureSyntax(tree, false) &&
      (!tree.self||tree.self_form!=SelfForm::kCreationBinding),Error::kOwnership);
}
template <class Operation>
void CheckParameterCaptureOperation(const ConcurrentParameterCapture& capture,
                                    std::span<const Operation> operations) {
  RequireTree(capture.operation.value < operations.size(), Error::kOwnership);
  const auto& read = operations[capture.operation.value];
  RequireTree(read.life == analysis::ValueLife::kRemoved && read.origin == capture.origin, Error::kOwnership);
}
ConcurrentCompletion Recompute(const analysis::ValueProgram& graph) {
  auto built=BuildConcurrentCompletion(graph);
  if(const auto* error=std::get_if<ConcurrentFailure>(&built)) {
    if(error->kind==ConcurrentError::kResourceLimit)throw Error::kResourceLimit;
    if(error->kind==ConcurrentError::kWorkLimit)throw Error::kWorkLimit;
    throw Error::kOwnership;
  }
  auto proof=std::get<ConcurrentCompletion>(std::move(built));return proof;
}
template <class Input>
void CheckAsync(const ConcurrentAsyncEvidence& evidence, const Input& graph) {
  const auto checked = VerifyConcurrentAsync(evidence, graph);
  if (const auto* error = std::get_if<ConcurrentFailure>(&checked)) {
    if (error->kind == ConcurrentError::kResourceLimit) throw Error::kResourceLimit;
    if (error->kind == ConcurrentError::kWorkLimit) throw Error::kWorkLimit;
    throw Error::kOwnership;
  }
}
}
void VerifyConcurrentTree(const analysis::ValueProgram& graph,const EvaluationPlan& evaluation,
    const FunctionTree& tree,TreeFlow& flow) {
  if(!tree.concurrent){RequireTree(!evaluation.concurrent,Error::kOwnership);return;}
  Match(tree,graph.revision,graph.cfg_revision);
  if (const auto& capture = tree.concurrent->ParameterCapture()) {
    CheckParameterCaptureOperation(*capture, std::span{graph.ops});
    RequireTree(evaluation.cells && capture->cell.value < evaluation.cells->cells.cells.size() &&
        capture->cell.value < flow.cells.size() &&
        flow.cells[capture->cell.value] == tree.captures.front().symbol, Error::kOwnership);
    const auto& cell = evaluation.cells->cells.cells[capture->cell.value];
    const auto* storage = std::get_if<IncomingCell>(&cell.storage);
    RequireTree(storage && storage->depth == capture->depth && storage->slot.value == capture->slot.value &&
        cell.count == 0, Error::kOwnership);
  }
  if (tree.concurrent->Async()) {
    CheckAsync(*tree.concurrent->Async(), graph);
    RequireTree(!evaluation.concurrent,Error::kOwnership);return;
  }
  auto proof=Recompute(graph);
  RequireTree(!evaluation.concurrent || (proof.returns==evaluation.concurrent->returns&&proof.members==evaluation.concurrent->members&&proof.uses==evaluation.concurrent->uses),Error::kOwnership);
  std::vector<std::optional<AnchorId>> anchors;anchors.resize(graph.ops.size());
  for(const auto& placement:tree.operations) {
    if(placement.operation.value>=proof.members.size()||!proof.members[placement.operation.value])continue;
    const auto* anchor=std::get_if<AnchorId>(&placement.node);
    RequireTree(anchor&&!anchors[placement.operation.value],Error::kOwnership);anchors[placement.operation.value]=*anchor;
  }
  flow.notifications.resize(proof.returns.size());
  for(std::size_t i=0;i<proof.returns.size();++i) {
    const auto& port=proof.returns[i];const auto anchor=anchors[port.notification.value];
    RequireTree(anchor&&anchor->value<tree.anchors.size()&&flow.statements[port.returned.value]&&
        tree.anchors[anchor->value].origin==TreeOriginId{graph.ops[port.notification.value].origin.value},Error::kOwnership);
    const auto statement=*flow.statements[port.returned.value];
    RequireTree(statement.value<tree.statements.size()&&std::holds_alternative<ReturnStmt>(tree.statements[statement.value].statement),Error::kOwnership);
    flow.notifications[i]={port.notification,port.returned,port.value,statement,*anchor};
  }
}
void VerifyOriginalConcurrent(const FunctionTree& tree,const OriginalFlow& original) {
  const bool expected_sync = !original.concurrent_operations.empty();
  RequireTree(tree.concurrent.has_value() == (original.concurrent_async || expected_sync) &&
      !(original.concurrent_async && expected_sync), Error::kOwnership);
  if (!tree.concurrent) {
    RequireTree(original.notifications.empty(), Error::kOwnership);
    return;
  }
  Match(tree,original.value_revision,original.cfg_revision);
  if (const auto& capture = tree.concurrent->ParameterCapture()) {
    CheckParameterCaptureOperation(*capture, std::span{original.operations});
    RequireTree(original.cells && capture->cell.value < original.cells->bindings.size(), Error::kOwnership);
    const auto& cell = original.cells->bindings[capture->cell.value];
    const auto* depth = std::get_if<analysis::CapturedDepth>(&cell.storage.environment);
    RequireTree(depth && *depth == capture->depth && cell.storage.slot.value == capture->slot.value &&
        cell.binding == tree.captures.front().symbol, Error::kOwnership);
  }
  RequireTree((tree.concurrent->Async() != nullptr) == original.concurrent_async, Error::kOwnership);
  if (const auto* async = tree.concurrent->Async()) {
    RequireTree(!original.operations.empty() && original.notifications.empty(), Error::kOwnership);
    // The stored origins, block bounds, life and operation category are
    // independent of the projected tree. Async comparison needs no new CFG.
    CheckAsync(*async, original);
    return;
  }
  RequireTree(original.concurrent_operations.size()==original.operations.size(),Error::kOwnership);
  analysis::ValueProgram graph;graph.revision=original.value_revision;graph.cfg_revision=original.cfg_revision;
  auto copy=[&](auto& into,const auto& from){into.resize(from.size());std::copy(from.begin(),from.end(),into.begin());};
  copy(graph.values,original.values);
  graph.uses.reserve(original.uses.size());
  for (const auto& use : original.uses) graph.uses.push_back(use.Expand());
  copy(graph.blocks,original.blocks);
  copy(graph.edges,original.edges);copy(graph.exceptional_exits,original.exceptional_exits);copy(graph.origins,original.origins);copy(graph.phases,original.phases);
  graph.ops.resize(original.operations.size());
  for(std::size_t i=0;i<graph.ops.size();++i) {
    const auto& op=original.operations[i];RequireTree(op.block.value<graph.blocks.size()&&i>=graph.blocks[op.block.value].first_op.value,Error::kOwnership);
    graph.ops[i]={original.concurrent_operations[i],op.block,static_cast<std::uint32_t>(i-graph.blocks[op.block.value].first_op.value),op.first_use,op.use_count,op.result,op.normal,op.before_throw,op.exceptional,op.origin,op.life};
  }
  auto proof=Recompute(graph);
  RequireTree(proof.returns.size()==original.notifications.size(),Error::kOwnership);
  std::vector<std::optional<AnchorId>> anchors;anchors.resize(graph.ops.size());
  for(const auto& placement:tree.operations) {
    if(placement.operation.value>=proof.members.size()||!proof.members[placement.operation.value])continue;
    const auto* anchor=std::get_if<AnchorId>(&placement.node);RequireTree(anchor&&!anchors[placement.operation.value],Error::kOwnership);anchors[placement.operation.value]=*anchor;
  }
  for(std::size_t i=0;i<proof.returns.size();++i) {
    const auto& expected=proof.returns[i];const auto& port=original.notifications[i];
    RequireTree(port.notification==expected.notification&&port.returned==expected.returned&&port.value==expected.value&&
        original.operations[port.returned.value].statement==port.statement&&anchors[port.notification.value]==port.anchor&&
        port.statement.value<tree.statements.size()&&std::holds_alternative<ReturnStmt>(tree.statements[port.statement.value].statement)&&
        port.anchor.value<tree.anchors.size()&&tree.anchors[port.anchor.value].origin==TreeOriginId{graph.ops[port.notification.value].origin.value},Error::kOwnership);
  }
}
}
