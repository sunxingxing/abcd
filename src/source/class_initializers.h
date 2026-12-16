// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_INITIALIZERS_H_
#define ABCD_SOURCE_CLASS_INITIALIZERS_H_
#include "abcd/analysis/environment_index.h"
#include "abcd/analysis/value_ir.h"
#include <span>
#include "class_definitions.h"
#include "class_initializer_call.h"
#include "class_prototype.h"
#include "instance_initialization.h"
namespace abcd::analysis { struct ValueEnvironments; }
namespace abcd::source {
class ClassSelfOrder;
class CleanupBody;
class PrivateClassSignature;
// Borrow the checked phase graph, including catch edges. A Sendable module
// head must not be allocated again along any continuation of its Commit.
[[nodiscard]] bool CanReenterModuleHead(const analysis::ValueProgram&,
    analysis::WorkBlockId allocation, analysis::WorkBlockId entry);
// es2abc instance fields: a zero-length DEFINEMETHOD with a proved class home
// ancestry, stored once into a lexical slot. The class
// constructor loads that slot and CALLINITs it on its instance. This records
// the creator occurrence only; the slot's privacy, the constructor event and
// the body's field definitions are separate obligations.
struct ClassInstanceInitializer {
  analysis::OpId creation;
  std::optional<analysis::OpId> prototype;
  analysis::OpId method;
  analysis::OpId store;
  analysis::LexicalAddress slot;
  // Only the actual prototype supplies native field super semantics.
  // A constructor or method home requires a body which does not observe it.
  bool prototype_home = true;
  bool operator==(const ClassInstanceInitializer& other) const {
    return creation == other.creation && prototype == other.prototype && method == other.method &&
        prototype_home == other.prototype_home &&
        store == other.store && slot.depth.value == other.slot.depth.value && slot.slot.value == other.slot.slot.value;
  }
};
enum class ClassInitializerError : std::uint8_t { kInput, kFlow, kResourceLimit, kWorkLimit };
struct ClassInitializerCalls {
  ClassInitializerCalls() = default;
  // The vectors remain stable when the owning ValueProgram moves into
  // FunctionValues. An edit or an independent arena requires a new result.
  [[nodiscard]] bool Matches(const analysis::ValueProgram&) const;
  std::vector<ClassInitializerCall> calls;
  std::vector<ClassInstanceInitializer> instances;  // Sorted by (creation, method).

 private:
  explicit ClassInitializerCalls(const analysis::ValueProgram&);
  friend std::variant<ClassInitializerCalls, ClassInitializerError> FindClassInitializerCalls(
      const analysis::ValueProgram&);
  std::span<const analysis::ValueOp> operations_;
  std::span<const analysis::ValueDefinition> values_;
  std::span<const analysis::OperandUse> uses_;
  analysis::IrRevision revision_{};
  analysis::CfgRevision cfg_revision_{};
  bool bound_ = false;
};
[[nodiscard]] std::span<const ClassInstanceInitializer> InstanceInitializersAt(
    std::span<const ClassInstanceInitializer>, analysis::OpId creation);
// Fresh simplified normal IR. Identify a nonescaping zero-argument method's
// single call on its own class home object. Fresh common SSA availability proves
// creation/home/callee order across arbitrary CFG splits; block layout cannot
// impose a second admission condition. Names are never consulted.
// Cost is the common flow proof plus O(operations + uses), with def/use indexes.
// This establishes invocation identity only: moving the call into class syntax
// still needs body/return/field semantics and a class escape/effect corridor.
[[nodiscard]] std::variant<ClassInitializerCalls, ClassInitializerError> FindClassInitializerCalls(
    const analysis::ValueProgram&);
// Conditional projection: each property read in prototypes must separately be
// resolved to the builtin "prototype" data property by the source adapter.
// Body recovery must bind the same method occurrence into its class tree.
// Prototype reads with surviving later uses remain ordinary operations; this
// list also carries their spelling obligation. Initializer/accessor interleaving
// within one class remains rejected until their common ordering is proved.
// A retained class-valued write in the creator's Sendable module topology.
// The optional call witnesses membership in the verified static initializer
// corridor. A write alone proves neither single assignment nor source binding.
struct SendableClassStore {
  analysis::OpId creation, store;
  analysis::EnvironmentId environment;
  analysis::LexicalSlot slot;
  std::optional<analysis::OpId> initializer_call;
  bool operator==(const SendableClassStore&) const = default;
};
// Original module storage can be needed while reading class initializer
// families, before their own source placement is proved. Keep the same
// slot facts for the subsequent member projection on this unchanged graph.
enum class ClassStorageSource : std::uint8_t { kExplicit, kModulePrologue, kRecord };
class NativeModuleClassStorage {
 public:
  [[nodiscard]] static std::variant<NativeModuleClassStorage, ClassInitializerError> Build(
      const analysis::ValueProgram&, const analysis::ValueEnvironments&,
      std::span<const ClassInitializerCall>);
  [[nodiscard]] bool Matches(const analysis::ValueProgram&, const analysis::ValueEnvironments&) const;
  std::optional<analysis::OpId> Allocation(ClassStorageSource source = ClassStorageSource::kModulePrologue) const {
    if (source == ClassStorageSource::kExplicit || (requires_census_ && source != ClassStorageSource::kRecord))
      return {};
    return allocation_;
  }
  bool RequiresCensus() const { return requires_census_; }
  std::size_t RetainedBytes() const { return stores_.capacity() * sizeof(SendableClassStore); }
  std::vector<SendableClassStore> TakeStores() { return std::move(stores_); }
 private:
  NativeModuleClassStorage() = default;
  const analysis::ValueProgram* graph_ = nullptr;
  const analysis::ValueEnvironments* topology_ = nullptr;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  std::vector<SendableClassStore> stores_;
  std::optional<analysis::OpId> allocation_;
  bool requires_census_ = false;
};
struct ClassProjection {
  std::vector<std::optional<analysis::OpId>> owners;
  std::vector<analysis::OpId> prototypes;
  std::vector<ClassKeyEvaluation> key_evaluations;
  std::vector<SendableClassStore> sendable_stores;  // Sorted by store.
  // Implicit in native module syntax. The class stores above remain in the
  // original effect order and have their own class owners in `owners`.
  std::optional<analysis::OpId> sendable_allocation;
  // The closed record must exclude observations before head installation.
  bool requires_unobserved_head = false;
};

// Working occurrences backed by the original record-entry private-name proof.
// The premise is borrowed while projecting the unchanged creator; it does not
// provide the native field bodies or the tree's exception correspondence.
struct ClassPrivateInstallationInput {
  analysis::OpId creation, initializer_store, installation;
  const CleanupBody& original;
  const PrivateClassSignature& signature;
  const analysis::PrivateInstallationSite& premise;
  abc::ProfileId profile;
  const abc::FrameLayout& frame;
};
// The original occurrence and wire operands were checked against this
// unchanged arena. Keep the identities, not the original bodies or a copy of
// the graph, when evaluation borrows this evidence.
struct PrivateTemplateTable;
class ClassPrivateInstallation {
 public:
  [[nodiscard]] static std::variant<ClassPrivateInstallation, ClassInitializerError> Bind(
      const analysis::ValueProgram&, const ClassPrivateInstallationInput&);
  [[nodiscard]] bool Matches(const analysis::ValueProgram&) const;
  analysis::OpId Creation() const { return creation_; }
  analysis::OpId Store() const { return store_; }
  analysis::OpId Installation() const { return installation_; }
  const PrivateConstructorInitialization* ConstructorInitializer(abc::EntityOffset method) const {
    return method == constructor_ ? &constructor_initializer_ : nullptr;
  }
  std::shared_ptr<const PrivateTemplateTable> ShareTemplates() const { return templates_; }
  const PrivateTemplateTable* Templates() const { return templates_.get(); }
  const std::optional<analysis::PrivateNameWindow>& FieldWindow() const { return window_; }
 private:
  ClassPrivateInstallation() = default;
  friend struct ClassPrivateInstallationAccess;
  std::span<const analysis::ValueOp> operations_;
  std::span<const analysis::OperandUse> uses_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  analysis::OpId creation_, store_, installation_;
  std::optional<analysis::PrivateNameWindow> window_;
  std::shared_ptr<const PrivateTemplateTable> templates_;
  abc::EntityOffset constructor_;
  PrivateConstructorInitialization constructor_initializer_{};
};
struct ClassPrivateInstallations {
  std::vector<ClassPrivateInstallation> sites;
};
[[nodiscard]] std::variant<ClassProjection, ClassInitializerError> ProjectClassMembers(
    const analysis::ValueProgram&, std::span<const ClassInitializerCall>,
    std::span<const ClassDefinitionSite> = {}, const ClassSelfOrder* = nullptr,
    std::span<const ClassPrototypeRead> = {}, const analysis::ValueEnvironments* sendable = nullptr,
    ClassStorageSource storage = ClassStorageSource::kExplicit,
    const ClassInitializerCalls* checked_initializers = nullptr,
    std::span<const ClassPrivateInstallation> private_installations = {},
    NativeModuleClassStorage* module_storage = nullptr);
}
#endif
