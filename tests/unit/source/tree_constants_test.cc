// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/tree_constants.h"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>

#include "abcd/corpus/abc_file.h"

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool condition) { if (!condition) std::abort(); }
void Run(std::string_view name, bool element) {
  constexpr std::uint32_t kPool = 64, kMethod = 100, kName = 128;
  constexpr std::uint32_t kAliasSlots = 2;
  std::vector<std::uint8_t> bytes(256);
  for (std::uint32_t slot = 0; slot < kAliasSlots; ++slot)
    for (std::size_t i = 0; i < sizeof(kName); ++i)
      bytes[kPool + slot * sizeof(kName) + i] = kName >> (8 * i);
  bytes[kName] = static_cast<std::uint8_t>(name.size() * 2 + 1);
  std::copy(name.begin(), name.end(), bytes.begin() + kName + 1);
  char path[] = "/tmp/abcd-tree-constants-XXXXXX";
  const int fd = mkstemp(path);
  Check(fd >= 0);
  Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kMethod, kName, {}, {kAliasSlots, kPool}, {}, {}});
  for (const std::uint32_t count : {2U, 200U, 201U, 4096U}) {
    analysis::ValueProgram graph;
    for (std::uint32_t i = 0; i < count; ++i) {
      analysis::ValueOp op{};
      op.operation = analysis::ValueNamedRead{{i % kAliasSlots}};
      graph.ops.push_back(op);
    }
    analysis::ValueOp literal{};
    literal.operation = analysis::ValueString{{0}};
    graph.ops.push_back(literal);
    const auto names = [&](const auto& input) {
      return ResolveGlobalReadNames(file, header, index, {kMethod}, input);
    };
    Check(std::get<std::vector<std::u16string>>(names(graph)).empty());
    auto reads = graph;
    for (std::uint32_t i = 0; i < count; ++i)
      reads.ops[i].operation = analysis::ValueGlobalRead{{}, {i % kAliasSlots}};
    const auto reserved = names(reads);
    reads.ops.back().operation = analysis::ValueGlobalRead{{}, {kAliasSlots}};
    Check(std::holds_alternative<abc::MetadataError>(names(reads)));
    reads.ops.back().life = analysis::ValueLife::kRemoved;
    const auto resolved = ResolveTreeConstants(file, header, index, {kMethod}, graph);
    if (element) {
      Check(std::get<TreeConstantError>(reserved) == TreeConstantError::kElementName);
      Check(std::get<TreeConstantError>(resolved) == TreeConstantError::kElementName);
      continue;
    }
    Check(std::holds_alternative<TreeConstants>(resolved));
    const auto& constants = std::get<TreeConstants>(resolved);
    Check(std::get<std::vector<std::u16string>>(reserved) == constants.names);
    Check(std::get<std::vector<std::u16string>>(names(reads)) == constants.names);
    Check(constants.names.size() == 1 && constants.texts.size() == 1);
    Check(constants.names[0] == constants.texts[0]);
    Check(constants.names[0] == std::u16string(name.begin(), name.end()));
    for (std::uint32_t i = 0; i < count; ++i)
      Check(std::get<NameId>(constants.operations[i]) == NameId{0});
    Check(std::get<TextId>(constants.operations.back()) == TextId{0});
    if (name.starts_with("shared")) {
      auto members = graph;
      members.ops.pop_back();
      const auto only = std::get<TreeConstants>(
          ResolveTreeConstants(file, header, index, {kMethod}, members));
      Check(only.texts.empty() && only.names == constants.names);
      std::reverse(graph.ops.begin(), graph.ops.end());
      auto reordered = std::get<TreeConstants>(
          ResolveTreeConstants(file, header, index, {kMethod}, graph));
      Check(reordered.names == constants.names && reordered.texts == constants.texts);
      Check(std::get<TextId>(reordered.operations.front()) == TextId{0});
      reordered.names[0].clear();
      Check(reordered.texts == constants.texts);
      std::reverse(graph.ops.begin(), graph.ops.end());
      analysis::ValueOp guard{};
      guard.operation = analysis::ValueGuard{abc::PoolIndex{1}};
      graph.ops.push_back(guard);
      const analysis::OpId requested[]{{count + 1}};
      const auto mixed = std::get<TreeConstants>(
          ResolveTreeConstants(file, header, index, {kMethod}, graph, {}, requested));
      const auto& named = *std::get<std::shared_ptr<const NamedTdzConstant>>(mixed.operations.back());
      Check(mixed.names == constants.names && mixed.texts == constants.texts);
      Check(named.name == std::get<TextId>(mixed.operations[count]) && *named.spelling == mixed.texts[0]);
    }
  }
  // Signature-only constants share the same pool/entity deduplication, but
  // cannot overwrite live operations or claim elided-pure origins.
  analysis::ValueProgram residual;
  analysis::ValueOp removed{}; removed.operation = analysis::ValueNop{};
  removed.life = analysis::ValueLife::kRemoved; removed.origin = {0};
  residual.ops.push_back(removed); residual.origins.push_back({{0},{0},{}});
  const SignatureConstant requested[]{{{0},{1}}};
  const auto resolved = std::get<TreeConstants>(ResolveTreeConstants(file,header,index,{kMethod},residual,requested));
  Check(resolved.names.empty() && resolved.texts.size() == 1 &&
      resolved.texts[0] == std::u16string(name.begin(),name.end()));
  Check(std::get<TextId>(resolved.operations[0]) == TextId{0});
  const SignatureConstant outside_pool[]{{{0},{kAliasSlots}}};
  Check(std::holds_alternative<abc::MetadataError>(ResolveTreeConstants(
      file,header,index,{kMethod},residual,outside_pool)));
  const SignatureConstant duplicate[]{{{0},{0}},{{0},{1}}};
  Check(std::get<TreeConstantError>(ResolveTreeConstants(file,header,index,{kMethod},residual,duplicate)) == TreeConstantError::kSignatureLiteral);
  residual.ops[0].life = analysis::ValueLife::kLive;
  Check(std::get<TreeConstantError>(ResolveTreeConstants(file,header,index,{kMethod},residual,requested)) == TreeConstantError::kSignatureLiteral);
  residual.ops[0].life = analysis::ValueLife::kRemoved;
  residual.origins[0].disposition = analysis::OriginDisposition::kElidedPure;
  Check(std::get<TreeConstantError>(ResolveTreeConstants(file,header,index,{kMethod},residual,requested)) == TreeConstantError::kSignatureLiteral);
  Check(unlink(path) == 0);
}
}  // namespace
int main() {
  Run("pathStack", false);
  Run("sharedLongIdentifierForMemberLiteralAndGuard", false);
  Run("0", true);
  Run("01", false);
}
