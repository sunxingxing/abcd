// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <unistd.h>

#include <algorithm>
#include <bit>
#include <sstream>
#include <string>

#include "abcd/abc/literal_array.h"
#include "object_buffer.h"
#include "object_descriptor_file.h"
#include "staged_literal_names.h"
#include "abcd/analysis/value_simplify.h"
#include "abcd/source/method_context.h"
#include "analysis/ssa_fixture.h"
#include "source/allocation_actions.h"
#include "../../../src/source/tree_constants.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "abcd/analysis/value_import.h"

int main() {
  using namespace abcd;
  constexpr std::uint32_t kPool = 64;
  constexpr std::uint32_t kMethod = 210;
  constexpr std::uint32_t kLiteral = 300;
  constexpr std::uint32_t kKey = 500;
  constexpr std::uint32_t kPrimitiveLiteral = 11000;
  constexpr std::uint32_t kPrimitiveKeys = 900;
  constexpr std::uint32_t kPrimitiveValue = 980;
  constexpr std::uint32_t kFieldName = 1080;
  constexpr std::uint8_t kIndexedKey = 201;
  std::vector<std::uint8_t> bytes(50000);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < sizeof(value); ++i)
      bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
  };
  constexpr std::uint32_t kAccessorSlot = 11;
  constexpr std::uint32_t kAccessorLiteral = 400;
  constexpr std::array<std::uint32_t, 4> kAccessorLiterals{30000, 32000, 34000, 38000};
  constexpr std::array<std::uint32_t, 4> kAccessorCounts{200, 201, 400, 800};
  word(kPool + kAccessorSlot * sizeof(std::uint32_t), kAccessorLiteral);
  word(kAccessorLiteral, 4);
  bytes[kAccessorLiteral + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(kAccessorLiteral + 5, kKey);
  bytes[kAccessorLiteral + 9] = static_cast<std::uint8_t>(abc::LiteralTag::kAccessor);
  bytes[kAccessorLiteral + 10] = UINT8_MAX; // Payload is not an accessor identity.
  for (std::size_t scale = 0; scale < kAccessorLiterals.size(); ++scale) {
    word(kPool + (kAccessorSlot + 1 + scale) * sizeof(std::uint32_t), kAccessorLiterals[scale]);
    word(kAccessorLiterals[scale], 4 * kAccessorCounts[scale]);
    std::size_t cursor = kAccessorLiterals[scale] + sizeof(std::uint32_t);
    for (std::uint32_t i = 0; i < kAccessorCounts[scale]; ++i) {
      bytes[cursor++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
      word(cursor, 20000 + i * 8); cursor += sizeof(std::uint32_t);
      bytes[cursor++] = static_cast<std::uint8_t>(abc::LiteralTag::kAccessor);
      bytes[cursor++] = 0;
    }
  }
  constexpr std::uint32_t kAliasKeySlot = 16;
  word(kPool + kAliasKeySlot * sizeof(std::uint32_t), kKey);
  word(kPool, kLiteral);
  word(kPool + 4, 320);
  word(kPool + 8, 360);
  word(kPool + 12, 380);
  word(kPool + 7 * sizeof(std::uint32_t), kPrimitiveLiteral);
  word(kPool + 8 * sizeof(std::uint32_t), kFieldName);
  word(kPool + 9 * sizeof(std::uint32_t), 520);
  word(kPool + 10 * sizeof(std::uint32_t), kKey);
  constexpr std::array<std::uint32_t, 3> kScaleLiterals{2000, 5000, 8000};
  for (std::size_t scale = 0; scale < kScaleLiterals.size(); ++scale)
    word(kPool + (scale + 4) * sizeof(std::uint32_t), kScaleLiterals[scale]);
  word(kLiteral, 4);
  bytes[kLiteral + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(kLiteral + 5, kKey);
  bytes[kLiteral + 9] = static_cast<std::uint8_t>(abc::LiteralTag::kNull);
  word(320, 8);
  for (const auto at : {324U, 331U}) {
    bytes[at] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
    word(at + 1, kKey);
    bytes[at + 5] = static_cast<std::uint8_t>(abc::LiteralTag::kNull);
  }
  word(360, 4);
  bytes[364] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(365, kKey);
  bytes[369] = static_cast<std::uint8_t>(abc::LiteralTag::kMethod);
  word(370, kMethod);
  word(380, 4);
  bytes[384] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(385, 520);
  bytes[389] = static_cast<std::uint8_t>(abc::LiteralTag::kNull);
  bytes[kKey] = 9;
  std::copy_n("text", 4, bytes.begin() + kKey + 1);
  bytes[520] = 19;
  std::copy_n("__proto__", 9, bytes.begin() + 521);
  constexpr std::array<std::uint32_t, 3> kScaleCounts{200, 201, 402};
  for (std::size_t scale = 0; scale < kScaleCounts.size(); ++scale) {
    word(kScaleLiterals[scale], 4 * kScaleCounts[scale]);
    std::size_t at = kScaleLiterals[scale] + sizeof(std::uint32_t);
    for (std::uint32_t i = 0; i < kScaleCounts[scale]; ++i) {
      bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
      word(at, 20000 + i * 8);
      at += sizeof(std::uint32_t);
      bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kNull);
      bytes[at++] = 0;
    }
  }
  for (std::uint32_t i = 0; i < kAccessorCounts.back(); ++i) {
    const auto name = "k" + std::to_string(i);
    const auto at = 20000 + i * 8;
    bytes[at] = static_cast<std::uint8_t>(name.size() * 2 + 1);
    std::copy(name.begin(), name.end(), bytes.begin() + at + 1);
  }
  const auto string = [&](std::size_t at, std::string_view value) {
    bytes[at] = static_cast<std::uint8_t>(value.size() * 2 + 1);
    std::copy(value.begin(), value.end(), bytes.begin() + at + 1);
  };
  for (std::size_t i = 0; i < 4; ++i)
    string(kPrimitiveKeys + i * 20,
           std::array<std::string_view, 4>{"bool", "uint", "double", "str"}[i]);
  string(kPrimitiveValue, "hello");
  string(kFieldName, "field");
  word(kPrimitiveLiteral, 16);
  std::size_t at = kPrimitiveLiteral + sizeof(std::uint32_t);
  const auto key = [&](std::size_t index) {
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
    word(at, kPrimitiveKeys + index * 20);
    at += sizeof(std::uint32_t);
  };
  key(0);
  bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kBoolean);
  bytes[at++] = 1;
  key(1);
  bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger);
  word(at, UINT32_MAX);
  at += sizeof(std::uint32_t);
  key(2);
  bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kDouble);
  const auto real = std::bit_cast<std::uint64_t>(1.5);
  for (std::size_t i = 0; i < sizeof(real); ++i)
    bytes[at++] = static_cast<std::uint8_t>(real >> (8 * i));
  key(3);
  bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(at, kPrimitiveValue);
  char path[] = "/tmp/abcd-object-buffer-XXXXXX";
  const int fd = mkstemp(path);
  test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) ==
              static_cast<ssize_t>(bytes.size()));
  test::Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.file_size = bytes.size();
  header.layout = abc::DynamicLayout{};
  abc::MetadataIndex index;
  index.regions.push_back({200, 300, {}, {17, kPool}, {}, {}});
  const source::MethodConstants constants{file, header, index, {kMethod},
                                          {1024}};
  const auto member_graph = [&](std::uint32_t slot, unsigned installations,
                                bool wrong_key, bool escape,
                                bool aliases = false) {
    std::vector<std::uint8_t> code;
    const auto op = [&](abc::Opcode opcode) {
      code.push_back(static_cast<std::uint8_t>(opcode));
    };
    const auto word = [&](std::uint16_t n) {
      code.push_back(n);
      code.push_back(n >> 8);
    };
    const auto load = [&](std::uint8_t r) {
      op(abc::Opcode::kLDA_V8);
      code.push_back(r);
    };
    const auto save = [&](std::uint8_t r) {
      op(abc::Opcode::kSTA_V8);
      code.push_back(r);
    };
    op(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16);
    code.push_back(0);
    word(slot);
    save(0);
    if (escape) {
      op(abc::Opcode::kSTMODULEVAR_IMM8);
      code.push_back(0);
    }
    op(abc::Opcode::kLDA_STR_ID16);
    word(wrong_key ? 9 : 10);
    save(1);
    for (unsigned i = 0; i < installations; ++i) {
      const bool setter = i % 2;
      if (aliases) {
        op(abc::Opcode::kLDA_STR_ID16);
        word(setter ? kAliasKeySlot : 10);
        save(1);
      }
      load(0);
      op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8);
      code.push_back(0);
      word(0);
      code.push_back(setter ? 1 : 0);
      save(setter ? 3 : 2);
      op(abc::Opcode::kLDUNDEFINED);
      save(setter ? 2 : 3);
      op(abc::Opcode::kLDFALSE);
      op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
      code.insert(code.end(), {0, 1, 2, 3});
    }
    load(0);
    op(abc::Opcode::kRETURN);
    const auto body = test::Body(code);
    const auto method = std::get<analysis::SemanticMethod>(
        analysis::BuildSemanticMethod(body, header.profile, 4));
    const auto proof = std::get<analysis::SemanticProof>(
        analysis::VerifySemanticSource(body, method, 4, 0));
    const auto frame =
        std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 0, {}));
    auto graph = std::get<analysis::ValueProgram>(
        analysis::ImportNormalValues(body, method, proof, frame));
    test::Check(!std::holds_alternative<analysis::ValueSimplifyError>(
        analysis::SimplifyValues(graph, graph.revision)));
    return graph;
  };
  std::uint64_t previous_adapter_work = 0;
  for (const auto slot : {0U, kAccessorSlot})
    for (const auto installations : {1U, 2U, 3U, 200U, 201U, 400U, 800U}) {
      const auto graph = member_graph(slot, installations, false, false);
      auto read = source::ReadObjectDescriptors(graph, constants);
      const auto& plan = std::get<source::ObjectDescriptorPlan>(read);
      test::Check(plan.buffers.size() == 1 &&
                  plan.sites.size() == installations &&
                  plan.state.properties.size() == 1);
      const auto& property = plan.state.properties.front();
      test::Check(property.key == u"text");
      const auto& value = std::get<source::AccessorDefinition>(property.value);
      const auto getter_site =
          installations % 2 ? installations - 1 : installations - 2;
      test::Check(value.getter == plan.sites[getter_site].Method(
                                      abc::ClassMethodKind::kGetter));
      if (installations > 1) {
        const auto setter_site =
            installations % 2 ? installations - 2 : installations - 1;
        test::Check(value.setter == plan.sites[setter_site].Method(
                                        abc::ClassMethodKind::kSetter));
      } else
        test::Check(!value.setter);
      // The projection reports the storage it keeps. The read also needs
      // temporary discovery and corridor storage before that handoff.
      std::size_t low = 0;
      std::size_t high = analysis::SemanticBudget{}.bytes;
      while (low + 1 < high) {
        const auto mid = low + (high - low) / 2;
        if (std::holds_alternative<source::ObjectDescriptorPlan>(
                source::ReadObjectDescriptors(graph, constants, {mid, plan.work})))
          high = mid;
        else
          low = mid;
      }
      analysis::SemanticBudget exact{high, plan.work};
      test::Check(std::holds_alternative<source::ObjectDescriptorPlan>(
          source::ReadObjectDescriptors(graph, constants, exact)));
      --exact.work;
      test::Check(
          std::get<source::ObjectDescriptorError>(
              std::get<source::ObjectDescriptorReadFailure>(
                  source::ReadObjectDescriptors(graph, constants, exact))
                  .cause) == source::ObjectDescriptorError::kWorkLimit);
      ++exact.work;
      --exact.bytes;
      const auto shortage = std::get<source::ObjectDescriptorReadFailure>(
          source::ReadObjectDescriptors(graph, constants, exact));
      test::Check(std::visit([](const auto& cause) {
        using Cause = std::decay_t<decltype(cause)>;
        if constexpr (std::is_same_v<Cause, source::BodyEmitFailure>)
          return cause.kind == source::BodyEmitError::kResourceLimit;
        else
          return cause == Cause::kResourceLimit;
      }, shortage.cause));
      if (installations > 200)
        test::Check(plan.work < 3 * previous_adapter_work);
      previous_adapter_work = plan.work;
      std::cout << "adapter installations=" << installations
                << " work=" << plan.work << '\n';
    }
  test::Check(std::holds_alternative<source::ObjectDescriptorReadFailure>(
      source::ReadObjectDescriptors(member_graph(kAccessorSlot, 1, true, false),
                                    constants)));
  test::Check(std::holds_alternative<source::ObjectDescriptorReadFailure>(
      source::ReadObjectDescriptors(member_graph(kAccessorSlot, 1, false, true),
                                    constants)));
  const auto alias_graph = member_graph(kAccessorSlot, 3, false, false, true);
  const auto alias_plan = std::get<source::ObjectDescriptorPlan>(
      source::ReadObjectDescriptors(alias_graph, constants));
  test::Check(alias_plan.sites[0].key != alias_plan.sites[1].key &&
              alias_plan.state.properties.size() == 1);
  const auto alias_pair = std::get<source::AccessorDefinition>(
      alias_plan.state.properties[0].value);
  test::Check(alias_pair.getter ==
                  alias_plan.sites[2].Method(abc::ClassMethodKind::kGetter) &&
              alias_pair.setter ==
                  alias_plan.sites[1].Method(abc::ClassMethodKind::kSetter));
  const auto pinned_profile = header.profile;
  header.profile = abc::ProfileId::kUnknown;
  test::Check(std::get<source::ObjectDescriptorError>(
                  std::get<source::ObjectDescriptorReadFailure>(
                      source::ReadObjectDescriptors(alias_graph, constants))
                      .cause) == source::ObjectDescriptorError::kInput);
  header.profile = pinned_profile;
  std::uint64_t previous_work = 0;
  for (std::uint32_t slot = kAccessorSlot; slot < kAccessorSlot + 1 + kAccessorCounts.size(); ++slot) {
    const analysis::BufferedObjectCreation creation{{slot}};
    for (auto mode : {source::ObjectBufferMode::kData, source::ObjectBufferMode::kMethods})
      test::Check(std::get<source::BodyEmitFailure>(source::ReadObjectBuffer(creation, {}, constants, {}, mode)).object_error == source::ObjectBufferError::kValue);
    auto parsed = source::ReadObjectBuffer(creation, {}, constants, {}, source::ObjectBufferMode::kDescriptors);
    const auto& buffer = std::get<source::ObjectBuffer>(parsed);
    test::Check(buffer.keys.size() == (slot == kAccessorSlot ? 1 : kAccessorCounts[slot-kAccessorSlot-1]));
    for (std::size_t key = 0; key < buffer.keys.size(); ++key)
      test::Check(source::IsBufferAccessor(buffer, key) && !source::IsBufferMethod(buffer, key));
    test::Check(!source::IsBufferAccessor(buffer, buffer.keys.size()));
    source::ObjectBufferBudget exact; exact.work = buffer.work;
    test::Check(std::holds_alternative<source::ObjectBuffer>(source::ReadObjectBuffer(creation, {}, constants, exact, source::ObjectBufferMode::kDescriptors)));
    --exact.work;
    test::Check(std::get<source::BodyEmitFailure>(source::ReadObjectBuffer(creation, {}, constants, exact, source::ObjectBufferMode::kDescriptors)).object_error == source::ObjectBufferError::kWorkLimit);
    ++exact.work; exact.bytes = buffer.allocated_bytes;
    test::Check(std::holds_alternative<source::ObjectBuffer>(source::ReadObjectBuffer(creation, {}, constants, exact, source::ObjectBufferMode::kDescriptors)));
    --exact.bytes;
    test::Check(std::get<source::BodyEmitFailure>(source::ReadObjectBuffer(creation, {}, constants, exact, source::ObjectBufferMode::kDescriptors)).kind == source::BodyEmitError::kResourceLimit);
    std::ostringstream rejected;
    test::Check(std::holds_alternative<source::BodyEmitFailure>(source::WriteObjectBuffer(creation, {}, constants, rejected, {}, {})));
    test::Check(rejected.str().empty());
    const auto body = test::Body({static_cast<std::uint8_t>(abc::Opcode::kCREATEOBJECTWITHBUFFER_IMM8_ID16),
        0, static_cast<std::uint8_t>(slot), 0, static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 0, {}));
    const auto semantic = std::get<analysis::SemanticMethod>(analysis::BuildSemanticMethod(body, header.profile, 0));
    const auto proof = std::get<analysis::SemanticProof>(analysis::VerifySemanticSource(body, semantic, 0, 0));
    const auto graph = std::get<analysis::ValueProgram>(analysis::ImportNormalValues(body, semantic, proof, frame));
    const auto resolved = std::get<source::TreeConstants>(source::ResolveTreeConstants(file, header, index, {kMethod}, graph));
    for (const auto& property : resolved.properties)
      test::Check(std::holds_alternative<source::BufferedAccessorConstant>(property.value));
    source::FunctionSyntax syntax{}; syntax.method = {kMethod}; syntax.callable = source::CallableKind::kFunction;
    syntax.strictness = source::Strictness::kStrict; syntax.names = resolved.names; syntax.texts = resolved.texts;
    const auto control = std::get<source::ControlPlan>(source::BuildControlPlan(graph));
    const auto evaluation = std::get<source::EvaluationPlan>(source::BuildEvaluationPlan(graph));
    test::Check(std::holds_alternative<source::FunctionTreeFailure>(source::BuildFunctionTree(graph,
        control, evaluation, syntax, resolved.View())));
    source::LiteralPlan staged;
    staged.objects.push_back({{0}, 0, 0, source::LiteralForm::kStatements});
    test::Check(!source::CheckStagedLiteralNames(staged, {}, resolved.View(), resolved.names,
        [](std::uint64_t) {}, [](std::size_t, std::size_t) {}));
    auto data_control = resolved;
    for (auto& property : data_control.properties) property.value = source::TreeLiteral{source::NullLiteral{}};
    test::Check(source::CheckStagedLiteralNames(staged, {}, data_control.View(), data_control.names,
        [](std::uint64_t) {}, [](std::size_t, std::size_t) {}));
    for (auto& property : data_control.properties) property.value = source::BufferedMethodConstant{};
    test::Check(source::CheckStagedLiteralNames(staged, {}, data_control.View(), data_control.names,
        [](std::uint64_t) {}, [](std::size_t, std::size_t) {}));

    if (slot > kAccessorSlot + 1) test::Check(buffer.work < previous_work * 3);
    previous_work = buffer.work;
    std::cout << "accessors=" << buffer.keys.size() << " work=" << buffer.work << '\n';
  }
  for (const std::uint32_t slot : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U}) {
    analysis::ValueProgram values;
    values.origins.push_back({});
    for (const auto unused : {0, 1}) {
      static_cast<void>(unused);
      analysis::ValueOp allocation{};
      allocation.operation = analysis::ValueObjectAllocation{abc::PoolIndex{slot}};
      values.ops.push_back(allocation);
    }
    const auto typed = source::ResolveTreeConstants(file, header, index, {kMethod}, values);
    if (slot == 1 || slot == 2) {
      test::Check(std::get<source::TreeConstantError>(typed) == source::TreeConstantError::kObjectLiteral);
      continue;
    }
    const auto& resolved = std::get<source::TreeConstants>(typed);
    const auto first = std::get<source::AggregateConstant>(resolved.operations[0]);
    const auto second = std::get<source::AggregateConstant>(resolved.operations[1]);
    test::Check(first.first == second.first && first.count == second.count && resolved.properties.size() == first.count);
    if (slot >= 4 && slot <= 6) test::Check(first.count == kScaleCounts[slot - 4]);
    if (slot == 3) test::Check(resolved.names[resolved.properties[0].key.value] == u"__proto__");
    if (slot == 7) {
      test::Check(first.count == 4 && std::get<source::BooleanLiteral>(std::get<source::TreeLiteral>(resolved.properties[0].value)).value);
      test::Check(std::bit_cast<double>(std::get<source::NumberLiteral>(std::get<source::TreeLiteral>(resolved.properties[1].value)).bits) == UINT32_MAX);
      test::Check(std::get<source::NumberLiteral>(std::get<source::TreeLiteral>(resolved.properties[2].value)).bits == real);
      test::Check(resolved.texts[std::get<source::TextId>(std::get<source::TreeLiteral>(resolved.properties[3].value)).value] == u"hello");
    }
    analysis::SemanticBudget work_limit; work_limit.work = resolved.work - 1;
    test::Check(std::get<source::TreeConstantError>(source::ResolveTreeConstants(
        file, header, index, {kMethod}, values, work_limit)) == source::TreeConstantError::kWorkLimit);
    const auto encoded = test::Body({0x07, 0, static_cast<std::uint8_t>(slot), 0, 0x64});
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0, 0, {}));
    const auto input = std::get<analysis::SemanticMethod>(analysis::BuildSemanticMethod(encoded, header.profile, frame.registers));
    const auto proof = std::get<analysis::SemanticProof>(analysis::VerifySemanticSource(encoded, input, frame.registers, frame.locals));
    const auto graph = std::get<analysis::ValueProgram>(analysis::ImportNormalValues(encoded, input, proof, frame));
    const auto resolved_tree = std::get<source::TreeConstants>(source::ResolveTreeConstants(file, header, index, {kMethod}, graph));
    const auto control = std::get<source::ControlPlan>(source::BuildControlPlan(graph));
    const auto evaluation = std::get<source::EvaluationPlan>(source::BuildEvaluationPlan(graph));
    source::FunctionSyntax syntax{};
    syntax.method = {kMethod}; syntax.callable = source::CallableKind::kFunction;
    syntax.strictness = source::Strictness::kStrict;
    syntax.names = resolved_tree.names; syntax.texts = resolved_tree.texts;
    const auto built = std::get<source::ConstructedFunction>(source::BuildFunctionTree(graph,
        control, evaluation, syntax, resolved_tree.View()));
    const auto& tree=built.tree;
    test::Check(built.flow&&built.flow->original);
    test::CheckAllocationActions(tree,*built.flow->original);
    if(slot==0) {
      syntax.identity.contract=source::SourceContract::kLanguageSourceV5;
      const auto observable=std::get<source::ConstructedFunction>(source::BuildFunctionTree(graph,
          control,evaluation,syntax,resolved_tree.View()));
      test::Check(observable.flow&&observable.flow->original);
      bool unmodeled=false;
      for(const auto& operation:observable.flow->original->operations)
        unmodeled|=operation.completion==source::OriginalCompletionBoundary::kUnmodeled;
      test::Check(!unmodeled);
      test::CheckAllocationActions(observable.tree,*observable.flow->original);
    }
    test::Check(tree.properties.size() == first.count);
    test::Check(std::holds_alternative<source::TreeSemantics>(source::VerifyTreeSemantics(
        graph, control, evaluation, tree, resolved_tree.View())));
    auto changed = tree;
    changed.expressions[changed.properties[0].value.value].expression = source::TreeLiteral{source::UndefinedLiteral{}};
    test::Check(std::holds_alternative<source::TreeSemanticError>(source::VerifyTreeSemantics(
        graph, control, evaluation, changed, resolved_tree.View())));
    changed = tree;
    test::Check(changed.origins.size() > 1);
    changed.properties[0].origin = source::TreeOriginId{1};
    test::Check(std::holds_alternative<source::TreeSemanticError>(source::VerifyTreeSemantics(
        graph, control, evaluation, changed, resolved_tree.View())));
  }
  test::Check(unlink(path) == 0);
}
