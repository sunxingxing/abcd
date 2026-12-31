// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "super_store.h"
#include "binding_initializer.h"
#include "original_flow.h"
#include <algorithm>
#include "expression_children.h"
#include "expression_observation.h"
#include <limits>
namespace abcd::source {
namespace {
bool SameReceiver(const FunctionTree& tree, ExprId access, const OriginalFlow& original,
                  const OriginalSuperReceiver& proof) {
  if (tree.callable != CallableKind::kDerivedConstructor || tree.home_object != HomeObjectBinding::kClass ||
      tree.invocation != InvocationForm::kDeclared || tree.strictness != Strictness::kStrict ||
      tree.identity != original.identity || tree.method != original.method ||
      tree.value_revision != original.value_revision || tree.cfg_revision != original.cfg_revision ||
      proof.property != access || access.value >= tree.expressions.size()) return false;
  const auto* store = std::get_if<AssignmentExpr>(&tree.expressions[access.value].expression);
  if (!store || store->lookup != analysis::PropertyLookup::kSuper) return false;
  const auto* target = std::get_if<MemberTarget>(&store->target);
  if (!target || !std::holds_alternative<NameId>(target->key) || target->base != proof.base ||
      target->base == store->value) return false;
  const auto own_this = [&](ExprId id) {
    if (id.value >= tree.expressions.size()) return false;
    const auto* self = std::get_if<ThisExpr>(&tree.expressions[id.value].expression);
    return self && self->owner == tree.owner;
  };
  if (!own_this(target->base) || !own_this(store->value)) return false;
  // The derived receiver proof owns this exact base. The named store reads
  // the same SSA value twice, so the second direct read is initialized too.
  const auto first = proof.occurrence.value;
  if (first >= original.uses.size() || original.uses.size() - first < 2) return false;
  const auto& base = original.uses[first];
  const auto* value = std::get_if<analysis::ValueId>(&base.operand);
  if (!value || value->value >= original.values.size() ||
      original.values[value->value].life != analysis::ValueLife::kLive) return false;
  const auto& rhs = original.uses[first + 1];
  const auto* owner = std::get_if<analysis::OpId>(&base.owner);
  if (!owner || owner->value >= original.operations.size()) return false;
  const auto& op = original.operations[owner->value];
  return op.life == analysis::ValueLife::kLive && op.first_use == proof.occurrence &&
      op.use_count == 2 && op.intrinsic_expression == access && rhs.owner == base.owner &&
      base.life == analysis::ValueLife::kLive && rhs.life == analysis::ValueLife::kLive &&
      base.role == analysis::OperandRole::kBase && rhs.role == analysis::OperandRole::kStoredValue &&
      base.purpose == analysis::ReadPurpose::kOperand && rhs.purpose == analysis::ReadPurpose::kOperand &&
      base.operand == rhs.operand;
}
}
bool InitializedSuperThisStore(const FunctionTree& tree, ExprId access, const OriginalFlow& original) {
  return !original.super_receivers.empty() &&
      SameReceiver(tree, access, original, original.super_receivers.back());
}
bool ProjectedSuperThisStore(const FunctionTree& tree, ExprId access, const OriginalFlow& original,
                             const BindingInitializers& plan) {
  const auto& proofs = original.super_receivers;
  const auto proof = std::ranges::lower_bound(proofs, access, {}, &OriginalSuperReceiver::property);
  if (proof == proofs.end() || !SameReceiver(tree, access, original, *proof)) return false;
  const auto unchanged = [&](ExprId id) {
    return id.value < plan.replacements.size() && !plan.replacements[id.value] &&
        id.value < plan.transports.size() && !plan.transports[id.value] &&
        id.value < plan.read_literals.size() && !plan.read_literals[id.value] &&
        id.value < plan.read_sources.size() && !plan.read_sources[id.value];
  };
  const auto& store = std::get<AssignmentExpr>(tree.expressions[access.value].expression);
  return unchanged(access) && unchanged(proof->base) && unchanged(store.value);
}
std::vector<std::uint8_t> SuperStoreRhsCandidates(
    const FunctionTree& tree) {
  bool present = false;
  for (const auto& node : tree.expressions) {
    if (const auto* a = std::get_if<AssignmentExpr>(&node.expression))
      if (const auto* m = std::get_if<MemberTarget>(&a->target))
        present |= a->lookup == analysis::PropertyLookup::kSuper;
  }
  if (!present) return {};
  const auto n = tree.expressions.size();
  std::vector<std::size_t> offsets, cursor, pending, queue;
  std::vector<std::uint8_t> inert;
  RequireTree(n < std::numeric_limits<std::size_t>::max(), TreeStructureError::kResourceLimit);
  offsets.resize(n+1); cursor.resize(n);
  pending.resize(n); queue.resize(n); inert.resize(n);
  for (std::size_t i=0; i<n; ++i) {
    VisitExpressionChildren(tree,tree.expressions[i].expression,[&](ExprId child) {
      RequireTree(child.value<n,TreeStructureError::kRange);
      RequireTree(offsets[child.value+1]!=SIZE_MAX && pending[i]!=SIZE_MAX,TreeStructureError::kResourceLimit);
      ++offsets[child.value+1]; ++pending[i];
    });
  }
  for (std::size_t i=0; i<n; ++i) {
    RequireTree(offsets[i+1]<=SIZE_MAX-offsets[i],TreeStructureError::kResourceLimit);
    offsets[i+1]+=offsets[i]; cursor[i]=offsets[i];
  }
  std::vector<std::size_t> parents; parents.resize(offsets[n]);
  std::size_t head=0,tail=0;
  for(std::size_t i=0;i<n;++i) {
    const auto& node=tree.expressions[i].expression;
    // A fresh allocation still owns its original occurrence. With resource
    // failures excluded, allocation alone does not observe super lookup order.
    inert[i] = NormalValueEffects(node, {}, kSourceResourceFailures).Ordering() ==
        ExpressionEvaluation::kInert;
    if (const auto* object = std::get_if<ObjectExpr>(&node)) {
      for (std::uint32_t field = 0; field < object->properties.count; ++field) {
        const auto& property = tree.properties[object->properties.first + field];
        // Object entries own implicit operations in addition to their child
        // evaluations. Keep spread, prototype mutation and key coercion ordered.
        inert[i] &= property.effect == ObjectPropertyEffect::kDefine &&
            (property.key || property.computed_key) &&
            (!property.computed_key ||
             NormalPropertyKeyEffects(ComputedKey{*property.computed_key}, {}, kSourceResourceFailures)
                 .Ordering() == ExpressionEvaluation::kInert);
      }
    }
    // Only projected flow can close the initialization obligation: the
    // declaration, reaching value and read may change in a binding proposal.
    if(const auto* read=std::get_if<SymbolExpr>(&node))
      inert[i]=read->loading==analysis::ModuleLoading::kOrdinary &&
          read->domain==analysis::ModuleDomain::kOrdinary;
    VisitExpressionChildren(tree,node,[&](ExprId child){parents[cursor[child.value]++]=i;});
    if(!pending[i])queue[tail++]=i;
  }
  while(head<tail) {
    const auto child=queue[head++];
    for(auto edge=offsets[child];edge<offsets[child+1];++edge) {
      const auto parent=parents[edge];inert[parent]&=inert[child];
      if(--pending[parent]==0)queue[tail++]=parent;
    }
  }
  RequireTree(tail==n,TreeStructureError::kOwnership);
  return inert;
}
}
