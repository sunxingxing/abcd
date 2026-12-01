#ifndef ABCD_SOURCE_FAMILY_FUNCTION_H_
#define ABCD_SOURCE_FAMILY_FUNCTION_H_

#include <memory>

#include "function_file.h"
#include "default_body.h"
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
  FileFunction& Normal() { return std::get<FileFunction>(input_); }
  const FileFunction& Normal() const { return std::get<FileFunction>(input_); }
  FilePhasedFunction* Phase() { return std::get_if<FilePhasedFunction>(&input_); }
  const FilePhasedFunction* Phase() const { return std::get_if<FilePhasedFunction>(&input_); }
  const abc::MethodBody& Body() const { return Phase() ? Phase()->Body() : Normal().body; }
  const analysis::ValueProgram& Graph() const { return Phase() ? Phase()->Phases().Graph() : Normal().values.graph; }
  const RouteInputIdentity& Identity() const {
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->identity;
    return Phase() ? Phase()->Phases().Identity() : Normal().input.Identity();
  }
  abc::EntityOffset Method() const {
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->method;
    return Phase() ? Phase()->Phases().Target() : Normal().input.Method();
  }
  abc::EntityOffset Record() const {
    if (const auto* retired = std::get_if<RetiredInput>(&input_)) return retired->record;
    return Phase() ? Phase()->Record() : Normal().input.Record();
  }
  // The file reader admits these arrays with this occurrence. Revisions made
  // after discovery and shared phase owners cannot borrow that admission.
  std::size_t PrivateInputBytes() const {
    const auto bytes = []<class T>(const std::vector<T>& array) { return array.capacity() * sizeof(T); };
    const auto& body = Body();
    const auto& graph = Graph();
    return bytes(body.instructions) + bytes(body.tries) + bytes(body.handlers) +
        bytes(graph.blocks) + bytes(graph.edges) + bytes(graph.ops) + bytes(graph.values) +
        bytes(graph.uses) + bytes(graph.origins) + bytes(graph.exceptional_exits) +
        bytes(graph.input.sites) + bytes(graph.input.values) + bytes(graph.phases) +
        // The normal proof's charge already includes the lifted method. Its
        // separate environment, access and value facts also die with this input.
        // Module entry snapshots and enclosing proof storage are outside it.
        (Phase() ? Phase()->Phases().PrivateRawInputBytes() : Normal().input.Proof().allocated_bytes);
  }
  std::size_t RetirePrivateInput() {
    if (!std::holds_alternative<FileFunction>(input_) || Defaults()) return 0;
    const auto bytes = PrivateInputBytes();
    const RetiredInput stamp{Identity(), Method(), Record()};
    input_.emplace<RetiredInput>(stamp);
    return bytes;
  }
  CaptureChild Capture() const {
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
  std::span<const analysis::InstructionId> Children() const { return Phase() ? Phase()->Children() : Normal().input.Children(); }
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
  std::variant<FileFunction, FilePhasedFunction, RetiredInput> input_;
  std::optional<CaptureStorage> storage_;
  // The default proof already admits its owner. Methods without a signature
  // projection have no retained default-body storage.
  std::unique_ptr<DefaultBody> defaults_;
  MethodElapsed elapsed_;
};
}  // namespace abcd::source
#endif
