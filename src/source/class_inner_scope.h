// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_INNER_SCOPE_H_
#define ABCD_SOURCE_CLASS_INNER_SCOPE_H_
#include "class_self_scope.h"
#include "tree_checks.h"

namespace abcd::source {
struct TreeFlow;
struct EvaluationPlan;
class DefaultBody;
class FamilyFunction;
// A sealed lexical scope, not permission to publish a class. Creation/cleanup
// and public publication still require the creator's joint port relation.
class ClassInnerScopeProof {
 public:
  ClassInnerScopeProof(ClassInnerScopeProof&&) noexcept = default;
  static std::variant<std::shared_ptr<const ClassInnerScopeProof>,
                      ClassSelfInitializationFailure>
  Build(const ClassSelfInitializationInput&, const ClassSelfInitialization&,
        analysis::SemanticBudget = {});
  const ClassSelfScope& Scope() const {
    if (const auto* own = std::get_if<ClassSelfScopeProof>(&scope_))
      return own->Evidence();
    return std::get<ClassSelfScopeProof>(
        std::get<std::shared_ptr<const ClassInnerScopeProof>>(scope_)->scope_).Evidence();
  }
  static std::variant<std::shared_ptr<const ClassInnerScopeProof>, TreeStructureError>
  Select(std::shared_ptr<const ClassInnerScopeProof>, std::uint32_t family,
         std::uint32_t member, const analysis::ValueProgram&, TreeCheckBudget&,
         const EvaluationPlan* evaluation = nullptr,
         const DefaultBody* defaults = nullptr);
  static std::variant<std::shared_ptr<const ClassInnerScopeProof>, TreeStructureError>
  SelectSendable(SendableClassBinding, const FamilyFunction&, analysis::CapturedDepth,
                 TreeCheckBudget&);
  const SendableClassBinding* Sendable() const {
    return std::get_if<SendableClassBinding>(&scope_);
  }
  ClassNameBinding Binding() const { if (const auto* shared = Sendable()) return *shared; return Scope().binding; }
  void DeclareSendable(FunctionTree&, std::u16string_view, TreeCheckBudget&) const;
  bool SelfStorage(IncomingCell) const;
  bool SameClass(const ClassInnerScopeProof&) const;
  bool Inherits(const FunctionTree&, const TreeSymbol&) const;
  void Project(FunctionTree&, const analysis::ValueProgram&, const CellPlan*,
               const TreeFlow&, std::u16string_view, TreeCheckBudget&) const;
  const ClassSelfFamilyStamp& Owner() const { return owner_; }
  ClassSelfInitializationCost Cost() const { return cost_; }
  RouteInputIdentity Identity() const { return identity_; }
  abc::EntityOffset Creator() const { return creator_; }
  abc::EntityOffset Initializer() const { return owner_.method; }
  analysis::IrRevision CreatorRevision() const { return creator_revision_; }
  analysis::CfgRevision CreatorControlRevision() const {
    return creator_control_;
  }
  void Verify(const FunctionTree&, TreeCheckBudget&) const;

 private:
  bool NeedsSelfBinding(TreeCheckBudget&) const;
  struct Read {
    analysis::InputSiteId read;
    std::optional<analysis::InputSiteId> guard;
    std::optional<std::pair<analysis::OpId, analysis::OpId>> elided;
  };
  struct SignatureRead {
    analysis::InputSiteId site;
    analysis::OpId operation;
  };
  explicit ClassInnerScopeProof(ClassSelfScopeProof proof)
      : scope_(std::move(proof)) {}
  explicit ClassInnerScopeProof(std::shared_ptr<const ClassInnerScopeProof> root)
      : scope_(std::move(root)) {}
  explicit ClassInnerScopeProof(SendableClassBinding binding) : scope_(binding) {}
  std::variant<ClassSelfScopeProof, std::shared_ptr<const ClassInnerScopeProof>, SendableClassBinding> scope_;
  RouteInputIdentity identity_;
  ClassSelfFamilyStamp owner_;
  abc::EntityOffset creator_;
  analysis::IrRevision creator_revision_;
  analysis::CfgRevision creator_control_;
  std::size_t site_count_ = 0;
  std::vector<Read> reads_;
  std::vector<SignatureRead> signature_reads_;
  ClassSelfInitializationCost cost_;
};
void VerifyClassInnerScope(const FunctionTree&, TreeCheckBudget&);
}  // namespace abcd::source
#endif
