// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_SELF_ORDER_H_
#define ABCD_SOURCE_CLASS_SELF_ORDER_H_
#include <functional>
#include "abcd/analysis/semantic_validation.h"
#include "abcd/source/class_inner_binding.h"
#include "class_self.h"

namespace abcd::source {
struct FileFunction;
class ClassCreator;
class FunctionInput;
struct ClassInitializerFunction;
struct ClassSelfInitializationInput;
struct ClassSelfInitialization;
struct ClassSelfScope;
struct MethodConstants;
struct ClassInitializerWitness {
  ClassInitializerCall call;
  const ClassInitializerFunction& function;
  // Borrowed same-file, same-method constants for this initializer only.
  // Absence retains the conservative unresolved-literal capture barrier.
  const MethodConstants* constants = nullptr;
};
enum class ClassSelfOrderError : std::uint8_t {
  kOwner, kInput, kObservation, kResourceLimit, kWorkLimit
};
// Same-file occurrence-bound evidence joining a private self-store interval
// with context-free initialization of that fresh base class. The parent must
// remain unchanged and alive. Prototype spelling, the surrounding effect
// corridor and descendant capture publication remain separate obligations.
class ClassSelfOrder {
 public:
  ClassSelfOrder(const ClassSelfOrder&) = default;
  ClassSelfOrder& operator=(const ClassSelfOrder&) = default;
  ClassSelfOrder(ClassSelfOrder&&) noexcept = default;
  ClassSelfOrder& operator=(ClassSelfOrder&&) noexcept = default;
  static std::variant<ClassSelfOrder, ClassSelfOrderError> Build(
      const FileFunction&, std::span<const ClassInitializerWitness>,
      analysis::SemanticBudget = {});
  using CheckWitness = std::function<std::optional<ClassSelfOrderError>(const ClassInitializerWitness&)>;
  // The reader supplies a checked Closed body or retains a scoped proof of
  // this exact occurrence. The reader accounts for those retained inputs in
  // its owner. AllocatedBytes covers only the copyable order certificate.
  using ReadWitness = std::function<void(const ClassInitializerCall&, const CheckWitness&, analysis::SemanticBudget&)>;
  static std::variant<ClassSelfOrder, ClassSelfOrderError> Build(
      const ClassCreator&, analysis::SemanticBudget, const ReadWitness&);
  static std::variant<ClassSelfOrder, ClassSelfOrderError> BindInitialization(
      const ClassSelfInitializationInput&, const ClassSelfInitialization&,
      const ClassSelfScope&, analysis::SemanticBudget = {});
  std::span<const ClassSelfStore> Stores(const analysis::ValueProgram& graph) const;
  std::span<const analysis::OpId> Installations(
      const analysis::ValueProgram& graph) const {
    return Stores(graph).empty() ? std::span<const analysis::OpId>{}
                                 : installations_;
  }
  std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> Prefixes(
      const FunctionInput&, const analysis::ValueProgram&) const;
  std::size_t AllocatedBytes() const { return bytes_; }
  std::uint64_t Work() const { return work_; }
 private:
  ClassSelfOrder() = default;
  static std::variant<ClassSelfOrder, ClassSelfOrderError> Build(
      const ClassCreator&, std::span<const ClassInitializerWitness>,
      analysis::SemanticBudget, const ReadWitness*);
  std::vector<ClassSelfStore> stores_;
  std::vector<analysis::OpId> installations_;
  std::vector<std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> prefixes_;
  const analysis::SemanticInstruction* instructions_ = nullptr;
  const analysis::LocalCell* cells_ = nullptr;
  const analysis::ValueOp* operations_ = nullptr;
  const analysis::ValueDefinition* values_ = nullptr;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_;
  std::size_t operation_count_ = 0, value_count_ = 0, bytes_ = 0;
  std::uint64_t work_ = 0;
};
}  // namespace abcd::source
#endif
