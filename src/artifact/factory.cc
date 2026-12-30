// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <functional>
#include <mutex>

#include "abcd/abi/aapcs64.h"
#include "abcd/abi/linux_arm64.h"
#include "abcd/abi/sysv_arm64.h"
#include "abcd/arm64/decode.h"
#include "abcd/artifact/frontend.h"
#include "abcd/artifact/return_uses.h"
#include "abcd/elf/image.h"
#include "abcd/native/recover.h"

namespace abcd::artifact {
namespace {
template <class Policy, auto DefineFunction, auto DefineChecked, auto DefineReturnView,
          auto DefineOpenReturnObserver, class Linkage>
class NativeBackend final : public Backend {
 public:
  NativeBackend(const Image& image, Description description,
                native::Target target, native::AddressModel model, const Linkage& linkage)
      : image_(image),
        description_(description),
        target_(target),
        model_(model), linkage_(linkage) {}
  Description Describe() const override { return description_; }
  std::span<const Function> Functions() const override {
    return image_.functions;
  }
  Result Recover(std::size_t index, std::vector<FunctionArgument>* arguments,
                 RecoveryEvidence* evidence) const override {
    auto result = Calls().Recover(index, arguments, Policy::scalar.inputs, image_.data_windows, evidence);
    if (auto* source = std::get_if<Source>(&result))
      DefineFunction(*source, index);
    return result;
  }
  std::vector<std::size_t> InitialFunctionTable(VirtualAddress base) const override {
    const auto& objects = image_.data_objects;
    const auto it = std::ranges::lower_bound(objects, base.value, {}, &DataWindow::address);
    if (it == objects.end() || it->address != base.value) return {};
    return Calls().InitialFunctionTable(*it);
  }
  std::optional<CodeLocation> LocateCode(VirtualAddress address) const override {
    return Calls().LocateCode(address);
  }
  std::vector<RelativeCodeSlot> InitialCodeSlots(
      VirtualAddress base, unsigned stride, std::uint64_t upper) const override {
    return linkage_.InitialCodeSlots(base, stride, upper);
  }
  std::string RenderReturnView(const ReturnUseSummary& use) const override {
    if (use.target >= Functions().size() || use.sites.empty() || use.members.empty() ||
        use.layout != (use.stride ? ReturnLayout::kArray : ReturnLayout::kFixed)) return {};
    const auto reg = use.sites.front().result_register;
    if (!std::ranges::all_of(use.sites, [reg](const auto& site) {
          return site.result_register == reg;
        })) return {};
    return DefineReturnView(use.target, reg, use.stride, use.members, use.displacement, use.prefix,
                            use.slice_strides, use.pointees);
  }
  std::string RenderOpenReturnObserver() const override {
    if (!target_.roles.Valid()) return {};
    return DefineOpenReturnObserver(Policy::EnvironmentReturn(target_.roles), target_.roles.link);
  }
  std::optional<CheckedSource> RenderEnvironmentReturn(
      std::size_t index, std::size_t instructions) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid()) return {};
    const auto checks = Policy::EnvironmentReturn(target_.roles);
    CheckedSource result{};
    result.body.instructions = instructions;
    result.checked_registers = checks.general;
    result.checked_vector_low64 = checks.vector_low64;
    result.delegates_to_body = true;
    DefineChecked(result, index, {}, {});
    return result;
  }
  std::optional<CheckedSource> RenderRegionReturn(
      std::size_t index, EntryRegion&& region) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid()) return {};
    const auto& fn = image_.functions[index];
    const auto [begin, end] = region.stop_statement;
    if (fn.exceptions || fn.fragmented_instructions || fn.preemptible || !fn.refusal.empty() ||
        region.stops_or_faults_only || region.stops.size() != 1 ||
        region.stops.front().kind != EntryStop::Kind::kSupervisor ||
        begin >= end || end > region.text.size()) return {};
    CheckedSource result{};
    result.body.instructions = region.instructions;
    result.body.text = std::move(region.text);
    result.incomplete_before = region.stops.front().offset;
    const auto checks = Policy::EnvironmentReturn(target_.roles);
    result.checked_registers = checks.general;
    result.checked_vector_low64 = checks.vector_low64;
    DefineChecked(result, index, region.stop_statement, {});
    return result;
  }
  std::optional<CheckedSource> RenderDispatchReturn(
      std::size_t index, GuardedDispatch&& dispatch) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid() || target_.roles.link >= 32 ||
        dispatch.stops.empty() || dispatch.targets.empty()) return {};
    std::size_t previous = 0;
    for (const auto& [begin, end] : dispatch.stops) {
      if (begin < previous || begin >= end || end > dispatch.text.size()) return {};
      previous = end;
    }
    CheckedSource result{};
    result.guarded_dispatch = true;
    result.body.text = std::move(dispatch.text);
    result.body.instructions = dispatch.instructions;
    result.dependencies = std::move(dispatch.checked_dependencies);
    result.checked_registers = dispatch.checked_registers | (1u << target_.roles.link);
    result.checked_vector_low64 = dispatch.checked_vector_low64;
    DefineChecked(result, index, {}, dispatch.stops);
    if (result.body.text.empty()) return {};
    return result;
  }
  std::optional<CheckedSource> RecoverChecked(
      std::size_t index, std::span<const std::size_t> available) const override {
    auto result = Calls().RecoverChecked(index, available);
    if (result) DefineChecked(*result, index, {}, {});
    return result;
  }
  std::optional<EntryRegion> RecoverEntry(std::size_t index) const override {
    return Calls().RecoverEntry(index);
  }
  std::optional<OpenTailLeaf> RecoverOpenLeaf(std::size_t index) const override {
    return Calls().RecoverOpenLeaf(index);
  }
  std::optional<GuardedDispatch> RecoverDispatch(
      std::size_t index, std::span<const std::size_t> candidates,
      std::span<const std::size_t> checked_entries,
      std::span<const DispatchProposal> additional,
      std::optional<RecoveryEvidence::JumpBoundary> tail) const override {
    return Calls().RecoverDispatch(index, candidates, checked_entries, additional, tail);
  }
  bool ValidateDispatch(const DispatchSite& request, const GuardedDispatch& body,
                        std::size_t caller, std::span<const std::size_t> candidates,
                        std::span<const std::size_t> checked,
                        std::span<const DispatchProposal> additional) const override {
    return Calls().ValidateDispatch(request, body, caller, candidates, checked, additional);
  }

 private:
  const native::CallIndex& Calls() const {
    std::call_once(initialize_, [&] {
      calls_.emplace(image_.functions, model_, target_,
                     native::detail::Solve<Policy>, Policy::scalar, image_.entry_windows,
                     std::cref(linkage_));
    });
    return *calls_;
  }
  const Image& image_;
  const Description description_;
  const native::Target target_;
  const native::AddressModel model_;
  const Linkage& linkage_;
  mutable std::once_flag initialize_;
  mutable std::optional<native::CallIndex> calls_;
};
class ElfFactory final : public FrontendFactory {
 public:
  std::string_view Format() const override { return "elf"; }
  VisitResult Visit(Bytes input, const Visitor& visitor,
                    std::string_view profile) const override {
    auto parsed = elf::Parse(input);
    if (const auto* error = std::get_if<elf::Error>(&parsed))
      return Failure{0, error->reason, Stage::kFormat};
    auto& object = std::get<elf::Object>(parsed);
    if (object.image.architecture != Architecture::kArm64)
      return Failure{0, "unsupported_machine", Stage::kFormat};
    std::string_view origin = "explicit";
    if (profile.empty()) {
      origin = "default";
      profile = "arm64";
      if (object.bti_compatible || object.return_address_signing) {
        origin = "elf_gnu_property";
        if (object.bti_compatible)
          profile = object.return_address_signing ? "arm64+bti+pauth" : "arm64+bti";
        else
          profile = "arm64+pauth";
      }
    }
    auto isa = profile;
    const bool linux_profile = isa.starts_with("linux-arm64");
    if (linux_profile) isa.remove_prefix(6);
    const auto decode = arm64::SelectDecoder(isa);
    if (!decode) return Failure{0, "unsupported_profile", Stage::kFormat};
    auto roles = arm64::kRegisters;
    roles.entry_stack_alignment = abi::Aapcs64::entry_stack_alignment;
    const native::Target target{*decode, roles, arm64::Render,
                                object.image.data_order,
                                linux_profile ? abi::linux_arm64 : native::EnvironmentConvention{}};
    const auto model =
        object.kind == elf::Kind::kExecutable ? native::AddressModel::kFixed
        : object.kind == elf::Kind::kShared   ? native::AddressModel::kRebased
                                              : native::AddressModel::kSections;
    if (!object.code_windows.empty())
      object.image.functions = native::DiscoverFunctions(
          object.code_windows, object.entry, target, model);
    // PLT declarations describe linker code only. An explicit profile
    // remains authoritative for both the body and the stub.
    const bool signed_slots = object.module && object.module->signed_procedure_slots;
    std::optional<native::Decoder> stub_decoder;
    if (!object.procedure_slots.empty() && origin != "explicit" &&
        (signed_slots || object.bti_plt)) {
      const bool landing = object.bti_plt || object.bti_compatible;
      stub_decoder = arm64::SelectDecoder(signed_slots
          ? (landing ? "arm64+bti+pauth" : "arm64+pauth") : "arm64+bti");
    }
    struct Linkage {
      const elf::Object& object;
      const native::Decoder& decode;
      bool signed_slots;
      const ImportWrite* operator()(VirtualAddress address) const {
        if (object.procedure_slots.empty()) return nullptr;
        const auto at = address.value;
        const auto slot = abi::ProcedureLinkageSlot(object.CodeAt(at), at, decode, signed_slots);
        return slot ? object.ProcedureSlot(*slot) : nullptr;
      }
      auto InitialCodeSlots(VirtualAddress base, unsigned stride, std::uint64_t upper) const {
        return object.InitialCodeSlots(base, stride, upper);
      }
    };
    const Linkage linkage{object, stub_decoder ? *stub_decoder : target.decode, signed_slots};
    const NativeBackend<abi::Aapcs64, arm64::DefineFunction, arm64::DefineChecked,
                        arm64::DefineReturnView, arm64::DefineOpenReturnObserver, Linkage> backend(
        object.image,
        {Format(), "arm64",
         object.code_windows.empty() ? "sized_function_symbols"
                                     : "entry_control_flow",
         profile, 64, static_cast<unsigned>(object.kind),
         object.image.data_order, object.entry, object.module ? &*object.module : nullptr, origin},
        target, model, linkage);
    return visitor(backend);
  }
};
}  // namespace
const FrontendFactory* SelectFrontend(Bytes input) {
  static const ElfFactory factory;
  return elf::Matches(input) ? &factory : nullptr;
}
}  // namespace abcd::artifact
