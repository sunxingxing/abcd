// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXPRESSION_CONSTANTS_H_
#define ABCD_SOURCE_EXPRESSION_CONSTANTS_H_

#include <span>

#include "abcd/source/source_tree.h"
#include "class_creator.h"
#include "name_reservations.h"

namespace abcd::source {
struct FileFunction;
struct ObjectDescriptorPlan;
struct CarriedCapture;
struct CaptureCells;
struct SendableFunctionStorage;
class FunctionContext;
class DefaultBody;
struct DerivedCaptureInput;
// Constants are resolved by the ABC adapter before syntax construction. Pool
// indices never become executable tree operands. Entries are indexed by OpId.
// The signature proof retains pool uses when their owning operations are
// transferred out of the residual body.
enum class SignatureConstantKind : std::uint8_t { kString, kName, kArrayBuffer, kObjectBuffer };
struct SignatureConstant {
  analysis::OpId operation;
  abc::PoolIndex reference;
  SignatureConstantKind kind = SignatureConstantKind::kString;
};
struct AggregateConstant {
  std::uint32_t first;
  std::uint32_t count;
  AggregateKind kind = AggregateKind::kObject;
};
// Buffer methods and accessor placeholders are not language literal values.
// Method children bind by allocation/key ordinal; accessor bodies require the
// independently proved descriptor installation plan. Neither can be printed
// through a primitive fallback.
struct BufferedMethodConstant {};
struct BufferedAccessorConstant {};
using ConstantPropertyValue = std::variant<TreeLiteral, BufferedMethodConstant, BufferedAccessorConstant>;
struct ConstantProperty { NameId key; ConstantPropertyValue value; };
// Language-defined keys for input-backed intrinsic records. Resolve these
// once per method, like buffered keys; no pool ID reaches executable syntax.
struct IterResultConstant {
  // JSIterator::CreateIterResultObject, ECMA CreateIterResultObject steps 3/4.
  static constexpr std::uint32_t kProperties = 2;
  NameId value;
  NameId done;
};
// Record binding adapter supplies the same metadata slot and native symbol.
// Initialization is a declaration at this exact store, never an eager `let`.
struct ModuleStoreConstant {
  analysis::ModuleSlot slot;
  ModuleSymbol target;
  bool initialize = false;
};
struct SendableModuleReadConstant {
  analysis::LexicalSlot slot;
  ModuleSymbol target;
  analysis::ModuleDomain domain;
  enum class Form : std::uint8_t { kGuarded, kInitialized };
  Form form = Form::kGuarded;
};
struct SendableModuleStoreConstant {
  analysis::LexicalSlot slot;
  ModuleSymbol target;
  analysis::OpId creation;
  enum class Form : std::uint8_t { kFunction, kClassAssignment };
  Form form = Form::kFunction;
};
struct NamedTdzConstant {
  abc::PoolIndex original;
  TextId name;
  std::shared_ptr<const std::u16string> spelling;
};
// A synchronous expression input from the verified physical carrier owner.
// CellIds refer to the checked child working plan, not parent scopes or slots.
struct CarriedExpressionCells {
  FunctionOwnerId owner;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::span<const CellId> cells;
  NameId value_key;
  std::span<const CarriedCapture> captures{};
  std::span<const CellId> local_slots{};
};
using ExpressionConstant = std::variant<std::monostate, NameId, TextId, AggregateConstant, IterResultConstant, ModuleStoreConstant, SendableModuleReadConstant, SendableModuleStoreConstant,
    std::shared_ptr<const ClassTree>, std::shared_ptr<const NamedTdzConstant>>;
class PhasedDerivedProjection;
class DerivedPropertyReceivers;
struct ExpressionConstants {
  std::span<const ExpressionConstant> operations;
  std::size_t name_count = 0;
  std::size_t text_count = 0;
  std::optional<TextId> number_type_text;
  std::span<const ConstantProperty> properties;
  // Sorted guards proved by the constructor or transported by an exact
  // family capture edge. These become anchors; they do not read JS this.
  std::span<const analysis::OpId> receiver_guards;
  // Only retained during construction; semantic verification reproves this
  // exact owner/input/work pair before any immutable family is published.
  const FileFunction* implicit_constructor = nullptr;
  // Exact original invocation and work graph; the common derived-state solver
  // independently proves constructor identity through aliases, cells and phis.
  const FileFunction* derived_constructor = nullptr;
  const DerivedNativeProtocol* derived_protocol = nullptr;
  // Original same-owner context for independent explicit-frame projection.
  // Borrowed only through construction/verification, never by the printer.
  const FunctionContext* invocation_owner = nullptr;
  const DerivedCaptureInput* forwarding_captures = nullptr;
  // Borrowed naming-only index; actual scope/capture checks remain independent.
  const NameReservations* name_reservations = nullptr;
  ClassCreator class_creator;
  // Borrowed through synchronous draft/verification only; key IDs address
  // descriptor properties, not metadata slots or source variables.
  const ObjectDescriptorPlan* object_descriptors = nullptr;
  std::span<const NameId> object_keys;
  std::optional<CarriedExpressionCells> carried_cells;
  // Borrowed from this method's file-backed receiver analysis. Tree checking
  // binds its original sites to the proposed syntax without rerunning the solver.
  const PhasedDerivedProjection* phased_derived = nullptr;
  HostOperationSet host_operations;
  FamilySourceDestination destination = FamilySourceDestination::kUnspecified;
  std::shared_ptr<const ClassInnerScopeProof> sendable_class_scope;
  std::u16string_view sendable_class_name;
  const DefaultBody* derived_defaults = nullptr;
  // The family proved the receiver carrier across the actual arrow creation.
  // These original throwing checks keep their own source execution event.
  std::span<const analysis::OpId> lexical_receiver_checks;
  const DerivedPropertyReceivers* derived_property_receivers = nullptr;
  // The checked incoming creation edge for this phased body, if present.
  const CaptureCells* incoming_capture_cells = nullptr;
  std::shared_ptr<const SendableFunctionStorage> sendable_function_storage;
};
}  // namespace abcd::source
#endif
