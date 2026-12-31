// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FAMILY_FUNCTION_H_
#define ABCD_SOURCE_FAMILY_FUNCTION_H_

#include <memory>

#include "function_file.h"
#include "default_body.h"
#include "dynamic_async.h"
#include "phased_function_file.h"
#include "method_timing.h"

namespace abcd::source {
// Distinct owned flows, one family occurrence. Never manufacture a normal
// input from a phase graph. Phased defaults retain their own original input
// and freshly imported residual, never a normal default certificate.
class FamilyFunction {
 public:
  FamilyFunction(FileFunction function) : input_(std::move(function)) {}
  FamilyFunction(FilePhasedFunction function) : input_(std::move(function)) {}
  explicit FamilyFunction(std::shared_ptr<const DynamicAsync> function) : input_(std::move(function)) {}
  const DynamicAsync* Dynamic() const {
    const auto* leaf = std::get_if<std::shared_ptr<const DynamicAsync>>(&input_);
    return leaf ? leaf->get() : nullptr;
  }
  std::shared_ptr<const DynamicAsync> DynamicOwner() const {
    const auto* leaf = std::get_if<std::shared_ptr<const DynamicAsync>>(&input_);
    return leaf ? *leaf : nullptr;
  }
  FileFunction& Normal() { return std::get<FileFunction>(input_); }
  const FileFunction& Normal() const { return std::get<FileFunction>(input_); }
  FilePhasedFunction* Phase() { return std::get_if<FilePhasedFunction>(&input_); }
  const FilePhasedFunction* Phase() const { return std::get_if<FilePhasedFunction>(&input_); }
  const abc::MethodBody& Body() const {
    if (const auto* leaf = Dynamic()) return leaf->Body();
    return Phase() ? Phase()->Body() : Normal().body;
  }
  const analysis::ValueProgram& Graph() const { return Phase() ? Phase()->Phases().Graph() : Normal().values.graph; }
  const RouteInputIdentity& Identity() const {
    if (const auto* leaf = Dynamic()) return leaf->Identity();
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->identity;
    return Phase() ? Phase()->Phases().Identity() : Normal().input.Identity();
  }
  abc::EntityOffset Method() const {
    if (const auto* leaf = Dynamic()) return leaf->Method();
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->method;
    return Phase() ? Phase()->Phases().Target() : Normal().input.Method();
  }
  abc::EntityOffset Record() const {
    if (const auto* leaf = Dynamic()) return leaf->Record();
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->record;
    return Phase() ? Phase()->Record() : Normal().input.Record();
  }
  // Once all descendant writes have been checked, keep only the identity.
  // A projected signature still owns proof tied to its original method input.
  void RetirePrivateInput();
  CaptureChild Capture() const {
    if (const auto* leaf = Dynamic()) return CaptureChild{*leaf};
    return Phase() ? CaptureChild{*Phase(), Storage()} : CaptureChild{NormalCapture()};
  }
  CaptureFunction NormalCapture() const { return {Normal().input, Normal().values, Storage(), Normal().module_capture_prefix ? &*Normal().module_capture_prefix : nullptr, defaults_ ? &*defaults_ : nullptr, Normal().self_order ? &*Normal().self_order : nullptr}; }
  std::unique_ptr<DefaultBody>& Defaults() { return defaults_; }
  const std::unique_ptr<DefaultBody>& Defaults() const { return defaults_; }
  void SetDefaults(DefaultBody&& defaults) { defaults_ = std::make_unique<DefaultBody>(std::move(defaults)); }
  const CaptureStorage* Storage() const { return storage_ ? &*storage_ : nullptr; }
  const CellPlan* Cells() const { return Capture().Cells(); }
  MethodElapsed& Elapsed() { return elapsed_; }
  void SetStorage(CaptureStorage storage) { storage_ = std::move(storage); }
  void ClearStorage() { storage_.reset(); }
  std::span<const analysis::InstructionId> Children() const {
    if (Dynamic()) return {};
    return Phase() ? Phase()->Children() : Normal().input.Children();
  }
  std::span<const analysis::SemanticInstruction> Instructions() const {
    return Phase() ? std::span<const analysis::SemanticInstruction>(Phase()->Phases().TreeInput(Phase()->Body()).input.flow.instructions)
                   : std::span<const analysis::SemanticInstruction>(Normal().input.Input().instructions);
  }
 private:
  struct RetiredInput {
    RouteInputIdentity identity;
    abc::EntityOffset method;
    abc::EntityOffset record;
  };
  std::variant<FileFunction, FilePhasedFunction, RetiredInput, std::shared_ptr<const DynamicAsync>> input_;
  std::optional<CaptureStorage> storage_;
  // The default proof already admits its owner. Methods without a signature
  // projection have no retained default-body storage.
  std::unique_ptr<DefaultBody> defaults_;
  MethodElapsed elapsed_;
};
}  // namespace abcd::source
#endif
