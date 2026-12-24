// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <mutex>

#include "abcd/abi/aapcs64.h"
#include "abcd/arm64/decode.h"
#include "abcd/artifact/frontend.h"
#include "abcd/elf/image.h"
#include "abcd/native/recover.h"

namespace abcd::artifact {
namespace {
template <class Policy>
class NativeBackend final : public Backend {
 public:
  NativeBackend(const Image& image, Description description,
                native::Target target, native::AddressModel model)
      : image_(image),
        description_(description),
        target_(target),
        model_(model) {}
  Description Describe() const override { return description_; }
  std::span<const Function> Functions() const override {
    return image_.functions;
  }
  Result Recover(std::size_t index) const override {
    std::call_once(initialize_, [&] {
      calls_.emplace(image_.functions, model_, target_,
                     native::detail::Solve<Policy>);
    });
    auto result = calls_->Recover(index);
    if (auto* source = std::get_if<Source>(&result)) {
      source->text = "// Unsigned register-state semantics.\nvoid function_" +
                     std::to_string(index) + "(RegisterState& s) {\n" +
                     source->text + "}\n";
    }
    return result;
  }

 private:
  const Image& image_;
  const Description description_;
  const native::Target target_;
  const native::AddressModel model_;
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
    if (profile.empty()) profile = "arm64";
    const auto decode = arm64::SelectDecoder(profile);
    if (!decode) return Failure{0, "unsupported_profile", Stage::kFormat};
    const native::Target target{*decode, arm64::kRegisters, arm64::Render,
                                object.image.data_order};
    const auto model =
        object.kind == elf::Kind::kExecutable ? native::AddressModel::kFixed
        : object.kind == elf::Kind::kShared   ? native::AddressModel::kRebased
                                              : native::AddressModel::kSections;
    if (!object.entry_code.empty())
      object.image.functions = native::DiscoverFunctions(
          object.entry_code, object.code_base, object.entry, target, model);
    const NativeBackend<abi::Aapcs64> backend(
        object.image,
        {Format(), "arm64",
         object.entry_code.empty() ? "sized_function_symbols"
                                   : "entry_control_flow",
         profile, 64, static_cast<unsigned>(object.kind),
         object.image.data_order, object.entry},
        target, model);
    return visitor(backend);
  }
};
}  // namespace
const FrontendFactory* SelectFrontend(Bytes input) {
  static const ElfFactory factory;
  return elf::Matches(input) ? &factory : nullptr;
}
}  // namespace abcd::artifact
