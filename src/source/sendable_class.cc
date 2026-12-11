// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sendable_class.h"
#include "class_inner_scope.h"
#include "sendable_types.h"
#include <bit>
namespace abcd::source {
bool PrimitiveSendableType(abc::SendableTypeMask type) {
  constexpr auto unsupported=static_cast<unsigned>(abc::SendableFieldType::kTypeReference) |
      static_cast<unsigned>(abc::SendableFieldType::kGeneric);
  return type.bits && !(type.bits & unsupported);
}
bool GenericSendableType(abc::SendableTypeMask type) {
  return (type.bits & static_cast<unsigned>(abc::SendableFieldType::kGeneric)) &&
      !(type.bits & static_cast<unsigned>(abc::SendableFieldType::kTypeReference));
}
bool ReferenceSendableType(abc::SendableTypeMask type) {
  return (type.bits & static_cast<unsigned>(abc::SendableFieldType::kTypeReference)) &&
      !(type.bits & static_cast<unsigned>(abc::SendableFieldType::kGeneric));
}
std::optional<SendableFailure> VerifySendableClass(const ClassTree& tree,bool finished,analysis::SemanticBudget budget,std::uint64_t* work) {
  struct Cost {std::uint64_t initial;const analysis::SemanticBudget& budget;std::uint64_t* out;
    ~Cost(){if(out)*out=initial-budget.work;}} cost{budget.work,budget,work};
  const auto kind=tree.creation.creation.kind;
  if(kind==abc::ClassKind::kOrdinary) {
    if(!tree.sendable) {
      if(!finished || !tree.constructor)return {};
      const auto& family=tree.constructor->Family();
      if(family.root.value<family.members.size() && !family.members[family.root.value].tree.sendable)return {};
    }
  }
  SendableFailure at;at.method=tree.creation.creator;at.pc=tree.creation.pc;
  at.constructor=tree.creation.target;at.pool=tree.creation.creation.literal;
  const auto fail=[&](SendableError e){at.kind=e;return std::optional{at};};
  const auto step=[&](std::uint64_t n=1){if(n>budget.work)return false;budget.work-=n;return true;};
  if(!step())return fail(SendableError::kWorkLimit);
  if(kind!=abc::ClassKind::kSendable || !tree.sendable)return fail(SendableError::kCorrespondence);
  const auto& source=*tree.sendable;at.literal=source.literal;at.field_types=source.members.field_types;
  if(SendableOutput(tree.identity.contract)!=SendableOutputPolicy::kArkDirectiveV1)return fail(SendableError::kOutputPolicy);
  if(source.field_failure) {
    at.field=source.field_failure->field;at.cause=source.field_failure->kind;at.mask=source.field_failure_mask;
    return fail(SendableError::kFieldTypes);
  }
  if(source.members.kind!=kind || !source.members.field_types ||
      source.members.properties.size()!=tree.member_sites.size())
    return fail(SendableError::kCorrespondence);
  // ResolveConstructor ties this kind to the actual heritage operand.
  // Derived bodies still pass the common super/receiver protocol checks.
  if(tree.callable!=CallableKind::kBaseConstructor &&
      tree.callable!=CallableKind::kDerivedConstructor)return fail(SendableError::kHeritage);
  if(!tree.definitions.empty())return fail(SendableError::kPreparationGate);
  if(source.fields.instance_count>source.fields.fields.size())
    return fail(SendableError::kCorrespondence);
  const bool has_static_fields=source.fields.instance_count<source.fields.fields.size();
  if(has_static_fields && !tree.initializer_site)return fail(SendableError::kPreparationGate);
  for(std::size_t i=0;i<source.fields.fields.size();++i) {
    at.field=static_cast<std::uint32_t>(i);at.mask=source.fields.fields[i].type.bits;
    if(!step(std::bit_width(source.field_names.size())+1))return fail(SendableError::kWorkLimit);
    const auto* name=source.FieldName(i);
    if(!name)return fail(SendableError::kCorrespondence);
    // Class-field grammar, not IdentifierName/member-access grammar. The
    // pinned dynamic frontend rejects these field keys (including quotes).
    if(*name==u"constructor" || (*name==u"prototype" &&
        source.fields.fields[i].placement==abc::SendableFieldPlacement::kStatic))
      return fail(SendableError::kTypeSpelling);
    const auto placement=i<source.fields.instance_count
        ? abc::SendableFieldPlacement::kInstance : abc::SendableFieldPlacement::kStatic;
    if(source.fields.fields[i].placement!=placement)return fail(SendableError::kCorrespondence);
    // Both field placements have the same frontend storage mask. Static
    // fields retain their own definition; the annotation adds no runtime use.
    if(!PrimitiveSendableType(source.fields.fields[i].type) &&
        !ReferenceSendableType(source.fields.fields[i].type) &&
        !GenericSendableType(source.fields.fields[i].type))
      return fail(SendableError::kTypeSpelling);
  }
  at.field.reset();at.mask.reset();
  if(!finished)return {};
  if(!tree.BodiesPrepared() || !tree.omissions.empty())return fail(SendableError::kPreparationGate);
  if(tree.initializer) {
    const auto& initializer=*tree.initializer;
    const auto& occurrence=initializer.context.InitializerSite();
    if(initializer.call!=*tree.initializer_site || !occurrence ||
        occurrence->kind!=ClassInitializerKind::kStatic ||
        occurrence->creation!=tree.operation || occurrence->method!=initializer.call.method)
      return fail(SendableError::kCorrespondence);
  }
  const auto types=VerifySendableTypes(tree,budget);
  if(const auto* failure=std::get_if<SendableFailure>(&types))return *failure;
  if(!step(std::get<SendableTypeCost>(types).work))return fail(SendableError::kWorkLimit);
  const auto& constructor=tree.constructor->Family();
  if(constructor.root.value>=constructor.members.size())return fail(SendableError::kCorrespondence);
  const auto& root=constructor.members[constructor.root.value].tree;
  const SendableDirective expected{tree.creation.target,tree.creation.creator,tree.creation.pc,
      tree.creation.creation.constructor,tree.creation.creation.literal};
  if(root.sendable!=expected || root.callable!=tree.callable || root.ImplicitConstructor())
    return fail(SendableError::kCorrespondence);
  bool needs_name = false;
  if (tree.initializer) {
    const auto& fields = *tree.initializer;
    const auto& site = fields.context.InitializerSite();
    if (site && site->sendable_receiver) {
      if (site->kind != ClassInitializerKind::kStatic ||
          site->creation != tree.operation || fields.call.creation != tree.operation ||
          site->method != fields.call.method || fields.Tree().method != fields.context.Target() ||
          fields.Tree().identity != tree.identity || fields.context.Identity() != tree.identity)
        return fail(SendableError::kCorrespondence);
      needs_name = true;
    }
  }
  const SendableClassBinding expected_name{tree.creation.creator, tree.creation.original_pc.value_or(tree.creation.pc),
      tree.creation.creation.constructor, tree.creation.creation.literal};
  const auto closed=[&](const PreparedFamily& prepared,bool ctor)->std::optional<SendableFailure> {
    const auto& family=prepared.Family();
    if(family.root.value>=family.members.size())return fail(SendableError::kCorrespondence);
    const auto& body=family.members[family.root.value].tree;
    if(body.module_domain!=analysis::ModuleDomain::kSendable)return fail(SendableError::kEnvironment);
    if((family.root_capture && !family.root_capture->targets.empty()) || !body.captures.empty())return fail(SendableError::kCapture);
    for(const auto& member:family.members) {
      if(!step())return fail(SendableError::kWorkLimit);
      if(!member.tree.recovery_issues.empty())return fail(SendableError::kPreparationGate);
      if (member.tree.class_scope && member.tree.class_scope->Sendable()) {
        needs_name = true;
        const auto& scope = member.tree.class_inner;
        if (!step(tree.name.size())) return fail(SendableError::kWorkLimit);
        if (*member.tree.class_scope->Sendable() != expected_name || !scope ||
            scope->name.value >= member.tree.names.size() || member.tree.names[scope->name.value] != tree.name ||
            member.tree.class_scope->Identity() != tree.identity)
          return fail(SendableError::kCorrespondence);
      }
      for(const auto& alias:member.tree.modules) {
        if(!step())return fail(SendableError::kWorkLimit);
        if(alias.local || alias.access!=ModuleAccess::kReadOnly || alias.symbol.value>=member.tree.symbols.size() ||
            member.tree.symbols[alias.symbol.value].kind!=BindingKind::kModule)return fail(SendableError::kEnvironment);
      }
      if(member.tree.sendable && (!ctor || member.tree.owner!=body.owner))return fail(SendableError::kCorrespondence);
    }
    return {};
  };
  if(auto error=closed(*tree.constructor,true))return error;
  for(std::size_t i=0;i<tree.members.size();++i) {
    const auto& member=tree.members[i];
    if(!step())return fail(SendableError::kWorkLimit);
    if(!member)return fail(SendableError::kPreparationGate);
    if(auto error=closed(*member,false))return error;
    const auto* method=std::get_if<abc::ClassMethod>(&source.members.properties[i].value);
    const auto& family=member->Family();
    if(!method || family.members[family.root.value].tree.method!=method->target)
      return fail(SendableError::kCorrespondence);
  }
  return needs_name == tree.sendable_needs_name ? std::nullopt : fail(SendableError::kCorrespondence);
}
}
