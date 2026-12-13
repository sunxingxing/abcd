// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <filesystem>
#include <iostream>
#include <source_location>

#include "../../../src/source/creation_tree_context.h"
#include "../../../src/source/function_file.h"
#include "../../../src/source/method_performance.h"
#include "../../../src/source/object_descriptor_file.h"
#include "../../../src/source/runtime_name.h"
#include "../../../src/source/syntax_resolution.h"
#include "analysis/ssa_fixture.h"

using namespace abcd;
using namespace abcd::source;
namespace {
template <class T, class... U>
T Take(std::variant<U...> value,
       std::source_location at = std::source_location::current()) {
  if (auto* result = std::get_if<T>(&value)) return std::move(*result);
  std::cerr << "object creation variant at " << at.line() << '\n';
  std::abort();
}
void Run(const std::filesystem::path& path,
         std::optional<unsigned> scale = {}) {
  auto file =
      Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index =
      Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto lookup =
      Take<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = Take<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = Take<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  auto identity = MakeRouteInputIdentity(hash, header);
  identity.contract = kSourceContract;
  unsigned roots = 0;
  for (std::size_t i = 0; i < index.methods.size(); ++i) {
    const auto name = RuntimeName(index.methods[i]);
    if (scale ? name != "scale" : (name != "create" && name != "replace"))
      continue;
    ++roots;
    const auto parent = Take<FileFunction>(ReadFunctionValues(
        *file, header, index, {static_cast<std::uint32_t>(i)}, identity,
        InputCaptureMode::kConditional));
    const MethodConstants constants(*file, header, index, parent.input.Method(),
                                    {});
    const auto descriptors = Take<ObjectDescriptorPlan>(
        ReadObjectDescriptors(parent.values.graph, constants));
    const auto resolve = [&]() {
      return CreationTreeContext::ResolveObjectMembers(
          *file, header, index, lookup, roles, functions, parent,
          descriptors.sites, identity);
    };
    unsigned order_checks = 0;
    auto contexts = [&] {
      MethodPerformanceSession measure({}, [](void* state, const MethodPerformanceSample& sample) noexcept {
        if (sample.phase == MethodPhase::kEffectOrder) ++*static_cast<unsigned*>(state);
      }, &order_checks);
      return Take<ObjectCreationContexts>(resolve());
    }();
    if (scale) {
      test::Check(order_checks == 1);
      std::cout << "scale=" << *scale << " order_checks=" << order_checks << '\n';
    }
    test::Check(contexts.members.size() == (scale ? 2U * *scale : 3U));
    test::Check(std::holds_alternative<ObjectCreationContexts>(resolve()));

    auto damaged = descriptors.sites;
    ++damaged.front().order.value;
    test::Check(std::holds_alternative<CreationContextFailure>(
        CreationTreeContext::ResolveObjectMembers(*file, header, index, lookup,
                                                  roles, functions, parent,
                                                  damaged, identity)));
    const auto getter = std::find_if(
        contexts.members.begin(), contexts.members.end(), [](const auto& item) {
          return item.context->ObjectDefinition()->kind ==
                 abc::ClassMethodKind::kGetter;
        });
    const auto target = getter->context->Position();
    auto bad_index = index;
    bad_index.methods[target.value].name = "wrong";
    bad_index.methods[target.value].name_utf16_length = 5;
    const auto wrong_name = CreationTreeContext::ResolveObjectMembers(
        *file, header, bad_index, lookup, roles, functions, parent,
        descriptors.sites, identity);
    test::Check(std::get<CreationContextError>(
                    std::get<CreationContextFailure>(wrong_name).error) ==
                CreationContextError::kName);
    bad_index = index;
    ++bad_index.methods[target.value].code->arguments;
    const auto wrong_signature = CreationTreeContext::ResolveObjectMembers(
        *file, header, bad_index, lookup, roles, functions, parent,
        descriptors.sites, identity);
    test::Check(std::get<CreationContextError>(
                    std::get<CreationContextFailure>(wrong_signature).error) ==
                CreationContextError::kSignature);
    constexpr std::array<std::u16string_view, 4> expected{
        u"get value", u"set value", u"get readonly", u"get value"};
    for (std::size_t at = 0; at < contexts.members.size(); ++at) {
      auto& member = contexts.members[at];
      test::Check(member.context->ObjectDefinition()->creation ==
                  member.creation);
      test::Check(member.context->ObjectDefinition()->revision ==
                  parent.values.graph.revision);
      const auto key = std::to_string(at / 2);
      const auto expected_name =
          scale ? std::u16string(at % 2 ? u"set p" : u"get p") +
                      std::u16string(key.begin(), key.end())
                : std::u16string(name == "create" ? expected[at]
                                                  : expected[at + 1]);
      test::Check(member.context->Name() == expected_name);
      FunctionContext context{std::move(*member.context)};
      auto child = Take<FileFunction>(ReadFunctionValues(
          *file, header, index, context.Position(), identity,
          InputCaptureMode::kConditional, nullptr, &context));
      const auto syntax = Take<ResolvedSyntax>(ResolveFunctionSyntax(
          *file, header, index, context, child.body, child.values.graph,
          {static_cast<std::uint32_t>(at + 1)}, {},
          child.values.cells ? &*child.values.cells : nullptr,
          child.values.environments ? &*child.values.environments : nullptr));
      test::Check(syntax.syntax.inferred_name &&
                  syntax.syntax.names[syntax.syntax.inferred_name->value] ==
                      expected_name);
      test::Check(syntax.syntax.callable == CallableKind::kMethod);
    }
  }
  test::Check(roots == (scale ? 1U : 2U));
}
}  // namespace
int main(int argc, char** argv) {
  test::Check(argc == 2 || argc == 3);
  if (argc == 3) {
    Run(argv[1], static_cast<unsigned>(std::stoul(argv[2])));
    return 0;
  }
  Run(std::filesystem::path(argv[1]) / "default.abc");
  Run(std::filesystem::path(argv[1]) / "O0.abc");
}
