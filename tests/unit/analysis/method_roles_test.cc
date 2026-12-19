// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/instruction.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/analysis/creation_site_instructions.h"

#include <algorithm>
#include <unistd.h>

#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"

namespace {
void Scale(std::uint32_t count, abcd::abc::LiteralTag tag = abcd::abc::LiteralTag::kMethod,
           abcd::analysis::MethodRole expected = abcd::analysis::MethodRole::kOrdinary,
           std::optional<abcd::abc::LiteralTag> last = {}, bool enumerate = false) {
  using namespace abcd;
  constexpr std::uint32_t kPool = 64, kCaller = 80, kTarget = 100,
                          kLiteral = 128;
  constexpr std::uint32_t kPairBytes = 8, kEntriesPerPair = 2, kCountUnits = 2;
  const auto code = kLiteral + sizeof(std::uint32_t) + count * kPairBytes;
  std::vector<std::uint8_t> bytes(code);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < sizeof(value); ++i)
      bytes[at + i] = value >> (8 * i);
  };
  word(kPool, kLiteral);
  word(kLiteral, count * kEntriesPerPair * kCountUnits);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto at = kLiteral + sizeof(std::uint32_t) + i * kPairBytes;
    bytes[at] = static_cast<std::uint8_t>(i + 1 == count ? last.value_or(tag) : tag);
    word(at + 1, kTarget);
    bytes[at + 5] =
        static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate);
  }
  const auto uleb = [&](std::uint32_t value) {
    do {
      const auto part = value & 0x7f;
      value >>= 7;
      bytes.push_back(part | (value ? 0x80 : 0));
    } while (value);
  };
  uleb(0);
  uleb(0);
  uleb(count * 4 + 1 + static_cast<unsigned>(enumerate));
  uleb(0);
  const auto instructions = bytes.size();
  for (std::uint32_t i = 0; i < count; ++i)
    bytes.insert(bytes.end(), {7, 0, 0, 0});
  if (enumerate) bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kGETPROPITERATOR));
  bytes.push_back(0x65);
  char path[] = "/tmp/abcd-method-role-scale-XXXXXX";
  const auto fd = mkstemp(path);
  test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) ==
              static_cast<ssize_t>(bytes.size()));
  test::Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kCaller, kLiteral, {}, {1, kPool}, {}, {}});
  index.methods.resize(2);
  index.methods[0].offset = {kCaller};
  index.methods[0].code =
      abc::CodeInfo{{static_cast<std::uint32_t>(code)},
                    {static_cast<std::uint32_t>(instructions)},
                    0,
                    0,
                    count * 4 + 1 + static_cast<unsigned>(enumerate),
                    0};
  index.methods[1].offset = {kTarget};
  const auto lookup =
      std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(file, header, index, lookup));
  test::Check(roles.At({1}) == expected);
  const auto census = analysis::CreationSiteInstructions::Collect(file, header, index);
  test::Check(census && census->RoleUses().size() == count);
  const auto indexed = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(file, header, index, lookup, &*census));
  test::Check(indexed.At({1}) == expected);
  if (expected == analysis::MethodRole::kOrdinary) {
    using Census = analysis::CreationSiteInstructions;
    test::Check(!file.PrepareSnapshot());
    std::string cache;
    const auto fresh = Census::CollectIndexed(file, header, index, {}, &cache);
    test::Check(fresh && !cache.empty());
    const auto replay = Census::CollectIndexed(file, header, index, cache, nullptr);
    test::Check(replay && replay->RoleUses().size() == count);
    for (const auto* sites : {&*census, &*fresh, &*replay}) {
      const auto methods = sites->PropertyEnumerationMethods();
      test::Check(methods.size() == static_cast<unsigned>(enumerate));
      if (enumerate) test::Check(methods.front() == abc::MethodPosition{0});
    }
    // Empty methods between coded ones still occupy their original slots.
    // Cross multiple range boundaries and compare the serialized PC stream.
    auto multi = index;
    for (unsigned i = 0; i < 3; ++i) {
      auto method = index.methods.front();
      method.offset.value += i + 1;
      multi.methods.push_back(method);
    }
    std::string one, many;
    const auto serial = Census::CollectIndexed(file, header, multi, {}, &one);
    const auto parallel = Census::CollectIndexed(file, header, multi, {}, &many, 3);
    test::Check(serial && parallel && one == many);
    test::Check(std::ranges::equal(serial->InstructionCounts(), parallel->InstructionCounts()));
    test::Check(std::ranges::equal(serial->PropertyEnumerationMethods(), parallel->PropertyEnumerationMethods()));
    test::Check(std::ranges::equal(serial->RoleUses(), parallel->RoleUses(), [](auto a, auto b) {
      return a.caller == b.caller && a.slot == b.slot && a.kind == b.kind;
    }));
    multi.methods.back().code->instruction_bytes = header.file_size;
    test::Check(!Census::CollectIndexed(file, header, multi, {}, nullptr, 3));
    cache.pop_back();
    test::Check(!Census::CollectIndexed(file, header, index, cache, nullptr));
  }
  test::Check(unlink(path) == 0);
}
// Nested literal arrays (24.0): the root array references subarray A through
// `duplicates` kLiteralArray entries; A references the root back (a cycle)
// and holds the method. Every array is visited once; the role is found.
// With `distinct`, all but the last root entry reference their own empty
// subarray instead, so the root literal stays live while each subarray is visited.
void Nested(std::uint32_t duplicates, bool distinct = false) {
  using namespace abcd;
  constexpr std::uint32_t kPool = 64, kCaller = 80, kTarget = 100, kRoot = 128;
  constexpr std::uint32_t kEntryBytes = 5, kCountUnits = 2;
  const std::uint32_t empties = kRoot + 4 + duplicates * kEntryBytes;
  const std::uint32_t sub = empties + (distinct ? (duplicates - 1) * 4 : 0);
  const std::uint32_t code = sub + 4 + 2 * kEntryBytes + 3;
  std::vector<std::uint8_t> bytes(code);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < sizeof(value); ++i) bytes[at + i] = value >> (8 * i);
  };
  word(kPool, kRoot);
  word(kRoot, duplicates * kCountUnits);
  for (std::uint32_t i = 0; i < duplicates; ++i) {
    const auto at = kRoot + 4 + i * kEntryBytes;
    bytes[at] = static_cast<std::uint8_t>(abc::LiteralTag::kLiteralArray);
    word(at + 1, distinct && i + 1 < duplicates ? empties + i * 4 : sub);
  }
  word(sub, 3 * kCountUnits);
  bytes[sub + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kLiteralArray);
  word(sub + 5, kRoot);
  bytes[sub + 9] = static_cast<std::uint8_t>(abc::LiteralTag::kMethod);
  word(sub + 10, kTarget);
  bytes[sub + 14] = static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate);
  const auto uleb = [&](std::uint32_t value) {
    do {
      const auto part = value & 0x7f;
      value >>= 7;
      bytes.push_back(part | (value ? 0x80 : 0));
    } while (value);
  };
  uleb(0); uleb(0); uleb(5); uleb(0);
  const auto instructions = bytes.size();
  bytes.insert(bytes.end(), {7, 0, 0, 0, 0x65});
  char path[] = "/tmp/abcd-method-role-nested-XXXXXX";
  const auto fd = mkstemp(path);
  test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  test::Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic2400;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kCaller, kRoot, {}, {1, kPool}, {}, {}});
  index.methods.resize(2);
  index.methods[0].offset = {kCaller};
  index.methods[0].code = abc::CodeInfo{{code}, {static_cast<std::uint32_t>(instructions)}, 0, 0, 5, 0};
  index.methods[1].offset = {kTarget};
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto built = analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<analysis::MethodRoleIndex>(built).At({1}) == analysis::MethodRole::kOrdinary);
  const auto census = analysis::CreationSiteInstructions::Collect(file, header, index);
  test::Check(census.has_value());
  const auto indexed = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(file, header, index, lookup, &*census));
  test::Check(indexed.At({1}) == analysis::MethodRole::kOrdinary);
  test::Check(unlink(path) == 0);
}
}  // namespace

int main() {
  for (const std::uint32_t duplicates : {1, 2, 200, 201, 4000}) Nested(duplicates);
  for (const std::uint32_t duplicates : {2, 201, 4000}) Nested(duplicates, true);
  using namespace abcd;
  Scale(1, abc::LiteralTag::kMethod, analysis::MethodRole::kOrdinary, {}, true);
  for (const std::uint32_t count : {200, 201, 400, 800, 1600}) Scale(count);
  for (const std::uint32_t count : {200, 201, 402}) {
    Scale(count, abc::LiteralTag::kGeneratorMethod, analysis::MethodRole::kGenerator);
    Scale(count, abc::LiteralTag::kGetter, analysis::MethodRole::kGetter);
    Scale(count, abc::LiteralTag::kSetter, analysis::MethodRole::kSetter);
    Scale(count, abc::LiteralTag::kGetter, analysis::MethodRole::kConflict, abc::LiteralTag::kSetter);
  }
  constexpr std::uint32_t kCaller = 200, kTarget = 240, kPool = 64,
                          kOrdinary = 128, kGenerator = 160, kCode = 300;
  std::vector<std::uint8_t> bytes(512);
  const auto word = [&](std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < sizeof(value); ++i)
      bytes[at + i] = value >> (8 * i);
  };
  word(kPool, kOrdinary);
  word(kPool + 4, kGenerator);
  word(kPool + 8, kTarget);
  for (const auto offset : {kOrdinary, kGenerator}) {
    word(offset, 4);
    bytes[offset + 4] = offset == kOrdinary ? 6 : 7;
    word(offset + 5, kTarget);
    bytes[offset + 9] = 9;
  }
  // Object and array buffers exercise both MethodLiteral mutation paths.
  const std::vector<std::uint8_t> code{0, 0, 9, 0, 7, 0,   0,
                                       0, 6, 0, 1, 0, 0x65};
  std::copy(code.begin(), code.end(), bytes.begin() + kCode);
  constexpr std::uint32_t kOneCode = 400, kOtherCode = 420, kLegacyCode = 440;
  const std::vector<std::uint8_t> one{0, 0, 9, 0, 7, 0, 0, 0, 7, 0, 0, 0, 0x65};
  const std::vector<std::uint8_t> other{0, 0, 5, 0, 7, 0, 1, 0, 0x65};
  const std::vector<std::uint8_t> legacy{0, 0, 5, 0, 0xfc, 3, 0, 0, 0x65};
  std::copy(one.begin(), one.end(), bytes.begin() + kOneCode);
  std::copy(other.begin(), other.end(), bytes.begin() + kOtherCode);
  std::copy(legacy.begin(), legacy.end(), bytes.begin() + kLegacyCode);
  constexpr std::uint32_t kConstructorCode = 460;
  const std::vector<std::uint8_t> constructor{1, 0, 10, 0, 0x35, 0, 2,
                                              0, 0, 0,  0, 0,    0, 0x65};
  std::copy(constructor.begin(), constructor.end(),
            bytes.begin() + kConstructorCode);
  char path[] = "/tmp/abcd-method-roles-XXXXXX";
  const auto fd = mkstemp(path);
  test::Check(fd >= 0);
  test::Check(write(fd, bytes.data(), bytes.size()) ==
              static_cast<ssize_t>(bytes.size()));
  test::Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.profile = abc::ProfileId::kDynamic1206;
  header.layout = abc::DynamicLayout{};
  header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kCaller, kCode, {}, {3, kPool}, {}, {}});
  index.methods.resize(2);
  index.methods[0].offset = {kCaller};
  index.methods[0].code = abc::CodeInfo{{kCode}, {kCode + 4}, 0, 0, 9, 0};
  index.methods[1].offset = {kTarget};
  const auto lookup =
      std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto built =
      analysis::MethodRoleIndex::Build(file, header, index, lookup);
  const auto& roles = std::get<analysis::MethodRoleIndex>(built);
  test::Check(roles.At({0}) == analysis::MethodRole::kUnseen);
  test::Check(roles.At({1}) == analysis::MethodRole::kConflict);
  test::Check(!roles.At({2}));
  {
    const auto census = analysis::CreationSiteInstructions::Collect(file, header, index);
    test::Check(census.has_value() && census->RoleUses().size() == 2);
    const auto cached = analysis::MethodRoleIndex::Build(file, header, index, lookup, &*census);
    const auto& cached_roles = std::get<analysis::MethodRoleIndex>(cached);
    test::Check(cached_roles.At({0}) == roles.At({0}) && cached_roles.At({1}) == roles.At({1}));
  }
  auto movable = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(file, header, index, lookup));
  auto moved = std::move(movable);
  test::Check(!movable.At({0}) && movable.AllocatedBytes() == 0);
  test::Check(moved.At({1}) == analysis::MethodRole::kConflict);
  movable = std::move(moved);
  test::Check(!moved.At({0}) && moved.AllocatedBytes() == 0);
  test::Check(movable.At({1}) == analysis::MethodRole::kConflict);
  index.methods[0].code = abc::CodeInfo{{kOneCode}, {kOneCode + 4}, 0, 0, 9, 0};
  auto ordinary = analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<analysis::MethodRoleIndex>(ordinary).At({1}) ==
              analysis::MethodRole::kOrdinary);
  index.methods[0].code =
      abc::CodeInfo{{kConstructorCode}, {kConstructorCode + 4}, 1, 0, 10, 0};
  auto constructor_roles =
      analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<analysis::MethodRoleIndex>(constructor_roles).At({1}) ==
              analysis::MethodRole::kConflict);
  index.methods[0].code =
      abc::CodeInfo{{kOtherCode}, {kOtherCode + 4}, 0, 0, 5, 0};
  auto nonordinary =
      analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<analysis::MethodRoleIndex>(nonordinary).At({1}) ==
              analysis::MethodRole::kGenerator);
  index.methods[0].code =
      abc::CodeInfo{{kLegacyCode}, {kLegacyCode + 4}, 0, 0, 5, 0};
  const auto refused =
      analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<analysis::MethodRoleError>(
                  std::get<analysis::MethodRoleFailure>(refused).error) ==
              analysis::MethodRoleError::kLegacyLiteral);
  index.methods[0].code = abc::CodeInfo{{kCode}, {kCode + 4}, 0, 0, 9, 0};
  const auto missing = std::get<abc::MethodLookup>(
      abc::MethodLookup::Build(std::span(index.methods).first(1)));
  const auto bad =
      analysis::MethodRoleIndex::Build(file, header, index, missing);
  test::Check(std::get<abc::MethodTargetError>(
                  std::get<analysis::MethodRoleFailure>(bad).error) ==
              abc::MethodTargetError::kTargetMissing);
  header.kind = abc::AbcKind::kStatic;
  const auto static_result =
      analysis::MethodRoleIndex::Build(file, header, index, lookup);
  test::Check(std::get<abc::MetadataError>(
                  std::get<analysis::MethodRoleFailure>(static_result).error) ==
              abc::MetadataError::kUnsupportedProfile);
  test::Check(unlink(path) == 0);
}
