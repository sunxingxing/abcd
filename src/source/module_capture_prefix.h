// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_CAPTURE_PREFIX_H_
#define ABCD_SOURCE_MODULE_CAPTURE_PREFIX_H_
#include "function_input.h"
#include "abcd/source/record_module_context.h"
#include "abcd/abc/method_target.h"
namespace abcd::source {
class FilePhasedFunction;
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
  static std::variant<std::optional<ModuleCapturePrefix>, ModulePrefixError> Build(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const abc::MethodInfo&, const RecordModuleContext&,
      const FunctionInput&, analysis::SemanticBudget);
  std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> For(const FunctionInput& input) const {
    return identity_ == input.Identity() && method_ == input.Method() &&
        instructions_ == input.Input().instructions.data() && cells_ == input.Proof().locals.cells.data()
        ? std::span(prefixes_) : std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>>{};
  }
  std::uint64_t Work() const { return work_; }
  std::size_t AllocatedBytes() const { return sizeof(*this) + prefixes_.capacity() * sizeof(decltype(prefixes_)::value_type); }
 private:
  ModuleCapturePrefix() = default;
  std::uint64_t work_ = 0;
  RouteInputIdentity identity_;
  abc::EntityOffset method_;
  // Move-stable immutable input arenas; never dereferenced as external owners.
  const analysis::SemanticInstruction* instructions_ = nullptr;
  const analysis::LocalCell* cells_ = nullptr;
  std::vector<std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> prefixes_;
};
struct PhasedCapturePrefixes {
  std::vector<std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> initializations;
  std::uint64_t work = 0;
  std::size_t bytes = 0;
  bool module_publications = false;
};
// Qualify original phase dominance against potential observations of private
// lexical environments. Only a qualified module entry can also publish to
// its named module slots during the prefix.
std::variant<PhasedCapturePrefixes, ModulePrefixError> BuildPhasedCapturePrefixes(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
    const abc::MethodLookup&, const abc::MethodInfo&, const RecordModuleContext*,
    const FilePhasedFunction&, analysis::SemanticBudget);
}
#endif
