// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_CAPTURE_PREFIX_H_
#define ABCD_SOURCE_MODULE_CAPTURE_PREFIX_H_
#include "function_input.h"
#include "abcd/source/record_module_context.h"
#include "abcd/abc/method_target.h"
namespace abcd::analysis { struct ExceptionFlow; class ExceptionSsa; }
namespace abcd::source {
class FilePhasedFunction;
struct MethodConstants;
// Borrow the original flow and its SSA. Indexed by instruction, for local
// observations only, never module publication.
[[nodiscard]] std::vector<bool> PrivatePhaseReads(
    const analysis::ExceptionFlow&, const analysis::ExceptionSsa&);
enum class ModulePrefixError { kResourceLimit, kWorkLimit, kRead, kChanged };
// OpenHarmony-v7.0-Release RuntimeDefinefunc does not invoke the new body.
// For a qualified module entry, its Sendable branch clones import binding
// metadata and installs the module head without accessing ordinary cells.
inline bool PrivateCaptureCreation(const abc::MetadataIndex& index,
    const abc::MethodTarget* target, abc::EntityOffset record, bool module_entry) {
  return target && (module_entry || !target->attributes.sendable) &&
      index.methods[target->position.value].owner_offset == record;
}
inline bool WritesLocalSendableSlot(const analysis::EnvironmentFlow& flow,
    std::size_t site, analysis::SendableAddress address) {
  if (site >= flow.before.size() || !flow.before[site]) return false;
  const auto resolved = flow.environments.Resolve(*flow.before[site], {address.depth, address.slot});
  const auto* slot = std::get_if<analysis::LexicalBinding>(&resolved);
  return slot && std::holds_alternative<analysis::EnvironmentId>(slot->environment);
}
class ModuleCapturePrefix {
 public:
  // One family reader owns this cache for the lifetime of its open file.
  class DataFile {
   public:
    explicit DataFile(const corpus::AbcFile& file) : file_(file) {}
   private:
    friend class ModuleCapturePrefix;
    const corpus::AbcFile& file_;
    std::optional<corpus::Sha256> hash_;
  };
  // Failure-only retry for a normal creator. Retain the original literal
  // barrier and require the independent family object verification as usual.
  static std::variant<bool, ModulePrefixError> ExtendData(
      const FunctionInput&, const MethodConstants&, analysis::InstructionId,
      analysis::CapturedSlot, std::optional<ModuleCapturePrefix>&, DataFile&);
  static std::variant<std::optional<ModuleCapturePrefix>, ModulePrefixError> Build(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const abc::MethodInfo&, const RecordModuleContext&,
      const FunctionInput&);
  std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> For(const FunctionInput& input) const {
    return identity_ == input.Identity() && method_ == input.Method() &&
        instructions_ == input.Input().instructions.data() && cells_ == input.Proof().locals.cells.data()
        ? std::span(prefixes_) : std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>>{};
  }
  std::size_t AllocatedBytes() const { return sizeof(*this) + prefixes_.capacity() * sizeof(decltype(prefixes_)::value_type); }
 private:
  ModuleCapturePrefix() = default;
  RouteInputIdentity identity_;
  abc::EntityOffset method_;
  // Move-stable immutable input arenas; never dereferenced as external owners.
  const analysis::SemanticInstruction* instructions_ = nullptr;
  const analysis::LocalCell* cells_ = nullptr;
  std::vector<std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> prefixes_;
};
struct SendableModuleInitialization {
  struct Store {
    analysis::LexicalSlot slot;
    analysis::OpId operation;
  };
  analysis::OpId head;
  std::vector<Store> stores;  // Sorted by slot.
};
struct PhasedCapturePrefixes {
  std::vector<std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> initializations;
  // Unique writes dominating all possible module observations. Family
  // qualification must still close foreign writes and prove stored values.
  std::optional<SendableModuleInitialization> sendable;
  bool module_publications = false;
};
// Qualify original phase dominance against potential observations of private
// storage. Only a qualified module entry can also publish through module slots
// during the prefix.
std::variant<PhasedCapturePrefixes, ModulePrefixError> BuildPhasedCapturePrefixes(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const abc::MethodInfo&, const RecordModuleContext*,
    const FilePhasedFunction&);
}
#endif
