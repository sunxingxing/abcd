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
class TreeCheckBudget;
// Borrow the checked phase graph, including catch edges. A Sendable module
// head must not be allocated again along any continuation of its Commit.
[[nodiscard]] bool CanReenterModuleHead(const analysis::ValueProgram&,
    analysis::WorkBlockId allocation, analysis::WorkBlockId entry, TreeCheckBudget&);
// es2abc instance fields: a zero-length DEFINEMETHOD whose home object is the
// class's own prototype read, stored once into a lexical slot. The class
// constructor loads that slot and CALLINITs it on its instance. This records
// the creator occurrence only; the slot's privacy, the constructor event and
// the body's field definitions are separate obligations.
struct ClassInstanceInitializer {
  analysis::OpId creation;
  analysis::OpId prototype;
  analysis::OpId method;
  analysis::OpId store;
  analysis::LexicalAddress slot;
  // The home object is the prototype read itself; otherwise it is another
  // member function, observable only through super, which the body must lack.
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
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;

 private:
  explicit ClassInitializerCalls(const analysis::ValueProgram&);
  friend std::variant<ClassInitializerCalls, ClassInitializerError> FindClassInitializerCalls(
      const analysis::ValueProgram&, analysis::SemanticBudget);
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
    const analysis::ValueProgram&, analysis::SemanticBudget = {});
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
class NativeModuleClassStorage {
 public:
  [[nodiscard]] static std::variant<NativeModuleClassStorage, ClassInitializerError> Build(
      const analysis::ValueProgram&, const analysis::ValueEnvironments&,
      std::span<const ClassInitializerCall>, analysis::SemanticBudget);
  [[nodiscard]] bool Matches(const analysis::ValueProgram&, const analysis::ValueEnvironments&) const;
  std::optional<analysis::OpId> Allocation() const { return allocation_; }
  std::size_t RetainedBytes() const { return stores_.capacity() * sizeof(SendableClassStore); }
  std::uint64_t Work() const { return work_; }
  std::vector<SendableClassStore> TakeStores() { return std::move(stores_); }
 private:
  NativeModuleClassStorage() = default;
  const analysis::ValueProgram* graph_ = nullptr;
  const analysis::ValueEnvironments* topology_ = nullptr;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  std::vector<SendableClassStore> stores_;
  std::optional<analysis::OpId> allocation_;
  std::uint64_t work_ = 0;
};
struct ClassProjection {
  std::vector<std::optional<analysis::OpId>> owners;
  std::vector<analysis::OpId> prototypes;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::vector<ClassKeyEvaluation> key_evaluations;
  std::vector<SendableClassStore> sendable_stores;  // Sorted by store.
  // Implicit in native module syntax. The class stores above remain in the
  // original effect order and have their own class owners in `owners`.
  std::optional<analysis::OpId> sendable_allocation;
};
enum class ClassStorageSource : std::uint8_t { kExplicit, kModulePrologue };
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
class ClassPrivateInstallation {
 public:
  [[nodiscard]] static std::variant<ClassPrivateInstallation, ClassInitializerError> Bind(
      const analysis::ValueProgram&, const ClassPrivateInstallationInput&, analysis::SemanticBudget = {});
  [[nodiscard]] bool Matches(const analysis::ValueProgram&) const;
  analysis::OpId Creation() const { return creation_; }
  analysis::OpId Store() const { return store_; }
  analysis::OpId Installation() const { return installation_; }
  const PrivateConstructorInitialization* ConstructorInitializer(abc::EntityOffset method) const {
    return method == constructor_ ? &constructor_initializer_ : nullptr;
  }
  const std::optional<analysis::PrivateNameWindow>& FieldWindow() const { return window_; }
  std::uint64_t Work() const { return work_; }
 private:
  ClassPrivateInstallation() = default;
  friend struct ClassPrivateInstallationAccess;
  std::span<const analysis::ValueOp> operations_;
  std::span<const analysis::OperandUse> uses_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_revision_;
  analysis::OpId creation_, store_, installation_;
  std::optional<analysis::PrivateNameWindow> window_;
  abc::EntityOffset constructor_;
  PrivateConstructorInitialization constructor_initializer_{};
  std::uint64_t work_ = 0;
};
struct ClassPrivateInstallations {
  std::vector<ClassPrivateInstallation> sites;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
[[nodiscard]] std::variant<ClassProjection, ClassInitializerError> ProjectClassMembers(
    const analysis::ValueProgram&, std::span<const ClassInitializerCall>, analysis::SemanticBudget = {},
    std::span<const ClassDefinitionSite> = {}, const ClassSelfOrder* = nullptr,
    std::span<const ClassPrototypeRead> = {}, const analysis::ValueEnvironments* sendable = nullptr,
    ClassStorageSource storage = ClassStorageSource::kExplicit,
    const ClassInitializerCalls* checked_initializers = nullptr,
    std::span<const ClassPrivateInstallation> private_installations = {},
    NativeModuleClassStorage* module_storage = nullptr);
}
#endif
